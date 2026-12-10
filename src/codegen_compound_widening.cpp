#include "codegen_utils.h"
#include "codegen_context.h"
#include "select_scope_columns.h"

#include <sqlite2orm/ast.h>

#include <sqlite2orm/utils.h>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sqlite2orm {

    namespace {

        /**
         *  The type of the C++ constant a literal result column is generated as, where the compiler
         *  gives every platform the same one: a decimal integer that fits an `int` is an `int`, a REAL
         *  a `double`, TRUE and FALSE a `bool`. A wider integer is a `long` or a `long long` by
         *  platform, and a hexadecimal one may come out unsigned or cast, so those stay unnamed.
         */
        std::optional<std::string> literalResultCppType(const AstNode& expression) {
            const AstNode& generatedNode = generatedOperandNode(expression);
            std::size_t foldedMinusSigns = 0;
            const AstNode* literal = generatesFoldedNegation(generatedNode)
                                         ? withoutFoldedSigns(generatedNode, foldedMinusSigns)
                                         : &generatedNode;
            if (auto* integerLiteral = dynamic_cast<const IntegerLiteralNode*>(literal)) {
                if (isHexadecimalIntegerLiteral(integerLiteral->value)) {
                    return std::nullopt;
                }
                std::string digits = withoutDigitSeparators(integerLiteral->value);
                digits.erase(0, std::min(digits.find_first_not_of('0'), digits.size()));
                if (digits.size() > std::numeric_limits<int>::digits10 + 1 ||
                    (!digits.empty() && std::stoll(digits) > std::numeric_limits<int>::max())) {
                    return std::nullopt;
                }
                return "int";
            }
            if (dynamic_cast<const RealLiteralNode*>(literal)) {
                return "double";
            }
            if (literal == &generatedNode && dynamic_cast<const BoolLiteralNode*>(literal)) {
                return "bool";
            }
            return std::nullopt;
        }

        /**
         *  The C++ type an arm reads a result column back through, where it can be named. A column
         *  reference is read back as the field it names, which the arm answers over its own FROM:
         *  `u.x` over `FROM u` and over `FROM t LEFT JOIN u` is `U::x`, an `int64_t`, in both arms,
         *  and only the second may answer NULL. A literal is read back as the C++ constant it is
         *  generated as: `SELECT 1` beside `a > 1` is an `int` beside a `bool`. A call sqlite_orm
         *  types as an argument carries the type of that argument: `likely(a > 1)` is a `bool`, and
         *  so is `coalesce(a > 1, a < 0)`, whose arguments all come out as one type.
         */
        std::optional<std::string> armResultCppType(const AstNode& expression,
                                                    const ReferencedColumnResolver& resolveColumn) {
            if (std::optional<std::string> cppType = generatedResultColumnCppType(expression, resolveColumn)) {
                return cppType;
            }
            const AstNode& generatedNode = generatedOperandNode(expression);
            if (dynamic_cast<const ColumnRefNode*>(&generatedNode) ||
                dynamic_cast<const QualifiedColumnRefNode*>(&generatedNode)) {
                if (const SourceTableColumn* column = resolveColumn(generatedNode)) {
                    return sourceColumnFieldCppType(*column);
                }
                return std::nullopt;
            }
            if (auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedNode)) {
                const auto& arguments = functionCall->arguments;
                if (functionCall->over || functionCall->filterWhere || functionCall->star || arguments.empty() ||
                    !std::all_of(arguments.begin(), arguments.end(), [](const AstNodePointer& argument) {
                        return argument != nullptr;
                    })) {
                    return std::nullopt;
                }
                const std::string functionLower = toLowerAscii(functionCall->name);
                if (functionLower == "likelihood" || functionLower == "likely" || functionLower == "unlikely") {
                    return armResultCppType(*arguments.front(), resolveColumn);
                }
                if (functionLower == "coalesce" || functionLower == "ifnull") {
                    // sqlite_orm reduces the arguments to a type of their own, which this names only
                    // where they agree: `coalesce(a, 2.5)` over a nullable INTEGER `a` is an
                    // `std::optional<int64_t>`, not the common type of the two.
                    const std::optional<std::string> cppType = armResultCppType(*arguments.front(), resolveColumn);
                    const bool sameTypeEverywhere =
                        cppType && std::all_of(arguments.begin(), arguments.end(), [&](const AstNodePointer& argument) {
                            return armResultCppType(*argument, resolveColumn) == cppType;
                        });
                    return sameTypeEverywhere ? cppType : std::nullopt;
                }
                return std::nullopt;
            }
            return literalResultCppType(expression);
        }

        /**
         *  `std::common_type` of arms that all come out as one of the arithmetic types a result
         *  column is read back as, which the usual arithmetic conversions rank: `bool` and `int`
         *  meet at `int`, either of them and `int64_t` at `int64_t`, anything and `double` at
         *  `double`. nullopt where some arm is of any other type, an `std::optional` included.
         */
        std::optional<std::string> commonArithmeticCppType(const std::vector<std::optional<std::string>>& cppTypes) {
            static constexpr std::array<std::string_view, 4> kRankedTypes{"bool", "int", "int64_t", "double"};
            size_t commonRank = 0;
            for (const auto& cppType: cppTypes) {
                const auto ranked = std::find(kRankedTypes.begin(), kRankedTypes.end(), *cppType);
                if (ranked == kRankedTypes.end()) {
                    return std::nullopt;
                }
                commonRank = std::max(commonRank, static_cast<size_t>(ranked - kRankedTypes.begin()));
            }
            return std::string(kRankedTypes[commonRank]);
        }

    }  // namespace

    std::vector<ResultColumnWidening> compoundSelectResultWidening(const CompoundSelectNode& compoundNode,
                                                                   const CodeGeneratorContext& context) {
        std::vector<const SelectNode*> arms;
        arms.reserve(compoundNode.selects.size());
        for (const auto& select: compoundNode.selects) {
            auto* armSelect = dynamic_cast<const SelectNode*>(select.get());
            if (!armSelect) {
                return {};
            }
            arms.push_back(armSelect);
        }
        if (arms.empty()) {
            return {};
        }
        const size_t columnCount = arms.front()->columns.size();
        for (const auto* arm: arms) {
            if (arm->columns.size() != columnCount) {
                return {};
            }
            for (const auto& column: arm->columns) {
                // A `*` names the columns of a row rather than an expression of its own, and a row
                // is read back through the struct it is mapped to, which holds a NULL already.
                if (!column.expression) {
                    return {};
                }
            }
        }
        // A column of an arm is read back over the FROM of that arm, and this stands in none of
        // them: each arm answers for its own columns through a scope of its own. An arm with no
        // FROM names no scope, and its references are read over the one this stands in.
        std::vector<std::unique_ptr<SelectScopeColumns>> armScopes;
        std::vector<ReferencedColumnResolver> armResolvers;
        std::vector<NullExtendedReference> armNullExtensions;
        armScopes.reserve(arms.size());
        armResolvers.reserve(arms.size());
        armNullExtensions.reserve(arms.size());
        for (const auto* arm: arms) {
            if (arm->fromClause.empty()) {
                armScopes.push_back(nullptr);
                armResolvers.emplace_back([&context](const AstNode& argument) {
                    return context.findReferencedColumn(argument);
                });
                armNullExtensions.emplace_back([](const AstNode&) {
                    return false;
                });
            } else {
                armScopes.push_back(std::make_unique<SelectScopeColumns>(*arm, context));
                armResolvers.push_back(armScopes.back()->resolver());
                armNullExtensions.push_back(armScopes.back()->nullExtension());
            }
        }
        std::vector<ResultColumnWidening> widenedColumns(columnCount);
        const SelectNode& leadingArm = *arms.front();
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            const AstNode& leadingExpression = *leadingArm.columns.at(columnIndex).expression;
            std::vector<std::optional<std::string>> armCppTypes;
            armCppTypes.reserve(arms.size());
            bool everyArmNeedsIntegerCast = true;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const AstNode& columnExpression = *arms[armIndex]->columns.at(columnIndex).expression;
                armCppTypes.push_back(armResultCppType(columnExpression, armResolvers[armIndex]));
                everyArmNeedsIntegerCast = everyArmNeedsIntegerCast && selectResultNeedsIntegerCast(columnExpression);
            }
            const bool everyArmTyped = std::all_of(armCppTypes.begin(), armCppTypes.end(), [](const auto& cppType) {
                return cppType.has_value();
            });
            if (!everyArmTyped) {
                // Where no type can be named here — a call sqlite_orm types as one of its arguments,
                // a column the scope does not resolve — an arm spelling the same expression over the
                // same sources is generated as the same code, and so comes out as the same type
                // whatever it is.
                const bool sameExpressionEverywhere = std::all_of(arms.begin(), arms.end(), [&](const SelectNode* arm) {
                    return arm->fromClause == leadingArm.fromClause &&
                           *arm->columns.at(columnIndex).expression == leadingExpression;
                });
                if (!sameExpressionEverywhere) {
                    continue;
                }
                widenedColumns[columnIndex].integerCast = everyArmNeedsIntegerCast;
                // Whether a call sqlite_orm types as an argument needs the widening turns on the
                // type its argument columns are read back as — `coalesce(b, c)` over INTEGER
                // columns carries the optional of the field and does not — which the arm answers
                // over its own FROM as a plain SELECT would. Every arm here is the same expression
                // over the same FROM, so every arm answers alike.
                widenedColumns[columnIndex].asOptionalAsPlainSelect = true;
                continue;
            }
            const bool sameTypeEverywhere =
                std::all_of(armCppTypes.begin(), armCppTypes.end(), [&](const auto& cppType) {
                    return cppType == armCppTypes.front();
                });
            // The type the compound reads the column back through, which is the type the arms that
            // carry it move to `std::optional` of. The other arms stay as they are: an arm
            // `std::optional<int>` and an arm `bool` still meet at `std::optional<int>`, while an
            // `std::optional<bool>` beside it has no common type at all.
            const std::optional<std::string> widenedCppType =
                sameTypeEverywhere ? armCppTypes.front() : commonArithmeticCppType(armCppTypes);
            if (!widenedCppType) {
                continue;
            }
            if (sameTypeEverywhere) {
                // Every arm is a bitwise operator here, so every arm comes out `int` and every arm is
                // cast: the arms move to `int64_t` together and keep their common type.
                widenedColumns[columnIndex].integerCast = everyArmNeedsIntegerCast;
            }
            bool someArmNeedsWidening = false;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const AstNode& columnExpression = *arms[armIndex]->columns.at(columnIndex).expression;
                someArmNeedsWidening = someArmNeedsWidening || resultNeedsAsOptional(columnExpression,
                                                                                     context,
                                                                                     armResolvers[armIndex],
                                                                                     armNullExtensions[armIndex]);
            }
            if (!someArmNeedsWidening) {
                continue;
            }
            // `upper(b) UNION ALL upper(c)` comes out `std::string` in both arms, and either arm
            // reads a NULL back as the empty string, so both arms move to
            // `std::optional<std::string>` together, whichever of them answers the NULL. So does
            // `u.y FROM u UNION u.y FROM t LEFT JOIN u`, the NULL of the second arm. `a > 1 UNION
            // ALL 1` is read back as the `int` of `std::common_type<bool, int>`, so the arm `1`
            // moves to `std::optional<int>`, and the NULL of the arm `a > 1` is read back through it.
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                if (armCppTypes[armIndex] == widenedCppType) {
                    widenedColumns[columnIndex].asOptionalArms.push_back(arms[armIndex]);
                }
            }
        }
        return widenedColumns;
    }

}  // namespace sqlite2orm
