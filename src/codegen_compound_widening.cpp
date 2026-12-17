#include "codegen_compound_widening.h"
#include "codegen_utils.h"
#include "codegen_context.h"
#include "codegen_literal_digits.h"
#include "codegen_select_from.h"
#include "select_scope_columns.h"

#include <sqlite2orm/ast.h>

#include <sqlite2orm/utils.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sqlite2orm {

    namespace {

        /**
         *  The type of the C++ constant a literal result column is generated as, as
         *  `generatedValueCppType` names it: an integer that fits an `int` is an `int`, decimal or
         *  hexadecimal, one generated `static_cast<int64_t>(...)` an `int64_t`, a REAL a `double`,
         *  TRUE and FALSE a `bool`. A wider integer constant is a `long` or a `long long` by
         *  platform; it is named `int64_t` here as well, and `armReadsDistinctInt64Type` tells it
         *  apart, as it does a row id.
         */
        std::optional<std::string> literalResultCppType(const AstNode& expression) {
            const AstNode& generatedNode = generatedOperandNode(expression);
            const std::optional<GeneratedValueCppType> valueType = generatedValueCppType(generatedNode);
            if (!valueType) {
                return std::nullopt;
            }
            switch (*valueType) {
                case GeneratedValueCppType::integer32:
                    return "int";
                case GeneratedValueCppType::integer64Literal:
                case GeneratedValueCppType::integer64Cast:
                    return "int64_t";
                case GeneratedValueCppType::real:
                    return "double";
                case GeneratedValueCppType::boolean:
                    // `-TRUE` is generated as the operator `c(0) - c(true)`, not a `bool` constant.
                    return dynamic_cast<const BoolLiteralNode*>(&generatedNode) ? std::optional<std::string>("bool")
                                                                                : std::nullopt;
                default:
                    return std::nullopt;
            }
        }

        /**
         *  What `answer` says of the one result column of a scalar subquery, asked over the subquery's
         *  own FROM, or `fallback` where the subquery is no single-column select: sqlite_orm reads
         *  `select(count<U>())` back as the `int` of `count<U>()`. A select with no FROM names no
         *  scope, and its references are read over the one around it. A column of a CTE the subquery
         *  reads is typed by the field the body writes for it (card 766).
         */
        template<class Answer, class Result>
        Result answerOverScalarSubquery(const SubqueryNode& subquery,
                                        const ReferencedColumnResolver& resolveColumn,
                                        const CodeGeneratorContext& context,
                                        Result fallback,
                                        const Answer& answer) {
            auto* nestedSelect = dynamic_cast<const SelectNode*>(subquery.select.get());
            if (!nestedSelect || nestedSelect->columns.size() != 1u || !nestedSelect->columns.front().expression) {
                return fallback;
            }
            const AstNode& nestedColumn = *nestedSelect->columns.front().expression;
            if (nestedSelect->fromClause.empty()) {
                return answer(nestedColumn, resolveColumn);
            }
            const SelectScopeColumns nestedScope(*nestedSelect, context, resolveColumn);
            return answer(nestedColumn, nestedScope.fieldResolver());
        }

        std::optional<std::string> commonArithmeticCppType(const std::vector<std::optional<std::string>>& cppTypes);

        /**
         *  The C++ type an arm reads a result column back through, where it can be named. A column
         *  reference is read back as the field it names, which the arm answers over its own FROM:
         *  `u.x` over `FROM u` and over `FROM t LEFT JOIN u` is `U::x`, an `int64_t`, in both arms,
         *  and only the second may answer NULL. A row id written `rowid<T>()` is read back as its
         *  `int64_t`; one of an alias with a rowid alias is that column, which the resolver answers.
         *  A literal is read back as the C++ constant it is generated as: `SELECT 1` beside `a > 1`
         *  is an `int` beside a `bool`. A call sqlite_orm types as an argument carries the type of
         *  that argument: `likely(a > 1)` is a `bool`, and so is `coalesce(a > 1, a < 0)`, whose
         *  arguments all come out as one type. A scalar subquery is read back as its one result
         *  column: `(SELECT count(*) FROM u)` is an `int`. A CASE is read back as the `R` of the
         *  `case_<R>` it is generated as: `CASE WHEN a > 1 THEN 1 END` beside `u.x` is an `int` beside
         *  an `int64_t`, and its NULL where no branch is taken was read back as 0 (card 756).
         */
        std::optional<std::string> armResultCppType(const AstNode& expression,
                                                    const ReferencedColumnResolver& resolveColumn,
                                                    const CodeGeneratorContext& context) {
            if (std::optional<std::string> cppType = generatedResultColumnCppType(expression, resolveColumn)) {
                return cppType;
            }
            const AstNode& generatedNode = generatedOperandNode(expression);
            if (dynamic_cast<const ColumnRefNode*>(&generatedNode) ||
                dynamic_cast<const QualifiedColumnRefNode*>(&generatedNode)) {
                if (const SourceTableColumn* column = resolveColumn(generatedNode)) {
                    return sourceColumnFieldCppType(*column);
                }
                if (readsImplicitRowId(generatedNode, resolveColumn)) {
                    return "int64_t";
                }
                return std::nullopt;
            }
            if (auto* subquery = dynamic_cast<const SubqueryNode*>(&generatedNode)) {
                return answerOverScalarSubquery(
                    *subquery,
                    resolveColumn,
                    context,
                    std::optional<std::string>(),
                    [&](const AstNode& nestedColumn, const ReferencedColumnResolver& nestedResolver) {
                        return armResultCppType(nestedColumn, nestedResolver, context);
                    });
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
                    return armResultCppType(*arguments.front(), resolveColumn, context);
                }
                if (functionLower == "coalesce" || functionLower == "ifnull") {
                    // sqlite_orm reduces the arguments to a type of their own, which this names only
                    // where they agree: `coalesce(a, 2.5)` over a nullable INTEGER `a` is an
                    // `std::optional<int64_t>`, not the common type of the two.
                    const std::optional<std::string> cppType =
                        armResultCppType(*arguments.front(), resolveColumn, context);
                    const bool sameTypeEverywhere =
                        cppType && std::all_of(arguments.begin(), arguments.end(), [&](const AstNodePointer& argument) {
                            return armResultCppType(*argument, resolveColumn, context) == cppType;
                        });
                    return sameTypeEverywhere ? cppType : std::nullopt;
                }
                if ((functionLower == "iif" || functionLower == "if") && arguments.size() == 3u) {
                    // sqlite_orm types the three-argument form as the common type of the two values
                    // the condition picks between, which for numbers is the usual arithmetic
                    // conversion: `iif(a > 0, (SELECT u.x FROM u WHERE u.id = a), 0)` is the `int64_t`
                    // of `U::x` beside the `int` of the `0`. Left unnamed, the arm went unwidened and
                    // the NULL of a subquery with no row was read back as 0 (card 774). A string
                    // literal is a `const char*` there, which meets an `std::string` beside it at
                    // `std::string`; two of them meet at no type named here and stay as written.
                    std::optional<std::string> thenCppType = armResultCppType(*arguments.at(1), resolveColumn, context);
                    std::optional<std::string> elseCppType = armResultCppType(*arguments.at(2), resolveColumn, context);
                    const auto meetsText = [](std::optional<std::string>& cppType,
                                              const AstNode& argument,
                                              const std::optional<std::string>& otherCppType) {
                        if (!cppType && otherCppType == "std::string" &&
                            dynamic_cast<const StringLiteralNode*>(&generatedOperandNode(argument))) {
                            cppType = otherCppType;
                        }
                    };
                    meetsText(thenCppType, *arguments.at(1), elseCppType);
                    meetsText(elseCppType, *arguments.at(2), thenCppType);
                    if (!thenCppType || !elseCppType) {
                        return std::nullopt;
                    }
                    if (thenCppType == elseCppType) {
                        return thenCppType;
                    }
                    return commonArithmeticCppType({thenCppType, elseCppType});
                }
                return std::nullopt;
            }
            if (auto* caseNode = dynamic_cast<const CaseNode*>(&generatedNode)) {
                return caseResultCppType(*caseNode, context);
            }
            return literalResultCppType(expression);
        }

        /**
         *  Whether the `int64_t` `armResultCppType` names an arm by is a 64-bit type of its own: a row
         *  id's, `rowid<T>()`, which sqlite_orm reads back as SQLite's `sqlite_int64`, a `long long`,
         *  where an INTEGER field is an `int64_t`, a `long` on Linux; an integer literal past `int`
         *  written as it is, `3000000000`, which is a `long` or a `long long` by platform; and a call
         *  sqlite_orm types as such an argument, `likely(u.rowid)` or `coalesce(u.rowid, 0)`, or a
         *  scalar subquery reads back, `(SELECT rowid FROM u)`.
         */
        bool armReadsDistinctInt64Type(const AstNode& expression,
                                       const ReferencedColumnResolver& resolveColumn,
                                       const CodeGeneratorContext& context) {
            if (readsImplicitRowId(expression, resolveColumn) ||
                generatedValueCppType(generatedOperandNode(expression)) == GeneratedValueCppType::integer64Literal) {
                return true;
            }
            if (auto* subquery = dynamic_cast<const SubqueryNode*>(&generatedOperandNode(expression))) {
                return answerOverScalarSubquery(
                    *subquery,
                    resolveColumn,
                    context,
                    false,
                    [&](const AstNode& nestedColumn, const ReferencedColumnResolver& nestedResolver) {
                        return armReadsDistinctInt64Type(nestedColumn, nestedResolver, context);
                    });
            }
            auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedOperandNode(expression));
            if (!functionCall) {
                return false;
            }
            const std::string functionLower = toLowerAscii(functionCall->name);
            if ((functionLower == "iif" || functionLower == "if") && functionCall->arguments.size() == 3u) {
                // Typed by the two values alone: the condition picks between them.
                return std::any_of(std::next(functionCall->arguments.begin()),
                                   functionCall->arguments.end(),
                                   [&](const AstNodePointer& argument) {
                                       return argument && armReadsDistinctInt64Type(*argument, resolveColumn, context);
                                   });
            }
            if (functionLower != "likelihood" && functionLower != "likely" && functionLower != "unlikely" &&
                functionLower != "coalesce" && functionLower != "ifnull") {
                return false;
            }
            return std::any_of(functionCall->arguments.begin(),
                               functionCall->arguments.end(),
                               [&](const AstNodePointer& argument) {
                                   return argument && armReadsDistinctInt64Type(*argument, resolveColumn, context);
                               });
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

        constexpr std::string_view kNullCppType = "std::nullptr_t";

        /**
         *  The type an arm reads a result column back through, as `armResultCppType` names it, and a
         *  string literal besides, which sqlite_orm reads back as an `std::string`: `u.y UNION ALL
         *  'q'` over a TEXT `u.y` is an `std::string` in both arms, and the arm `u.y` of the right
         *  side of a LEFT JOIN, or of a CTE column over it, still answers NULL. Only the arm as a
         *  whole is named so: a call over a string literal is typed by `armResultCppType` alone. A
         *  NULL literal is generated as `nullptr` and read back as `std::nullptr_t`.
         */
        std::optional<std::string> armRowCppType(const AstNode& expression,
                                                 const ReferencedColumnResolver& resolveColumn,
                                                 const CodeGeneratorContext& context) {
            if (std::optional<std::string> cppType = armResultCppType(expression, resolveColumn, context)) {
                return cppType;
            }
            if (std::optional<std::string> cppType = literalArmCppType(expression)) {
                return cppType;
            }
            if (dynamic_cast<const NullLiteralNode*>(&generatedOperandNode(expression))) {
                return std::string(kNullCppType);
            }
            return std::nullopt;
        }

        std::optional<std::string_view> optionalValueCppType(std::string_view cppType) {
            static constexpr std::string_view kOptionalPrefix = "std::optional<";
            if (cppType.substr(0, kOptionalPrefix.size()) != kOptionalPrefix || cppType.back() != '>') {
                return std::nullopt;
            }
            return cppType.substr(kOptionalPrefix.size(), cppType.size() - kOptionalPrefix.size() - 1);
        }

        /**
         *  Whether a value of the type `from` converts to `to` implicitly. The arithmetic types all
         *  convert into one another, an `std::optional` takes anything its value type takes, and
         *  nothing else converts: an `std::optional` gives its value only explicitly, an
         *  `std::string` holds no number. A `nullptr` converts to an `std::string`, through the
         *  `const char*` it takes, and to no number.
         */
        bool convertsImplicitly(std::string_view from, std::string_view to) {
            static constexpr std::array<std::string_view, 4> kArithmeticTypes{"bool", "int", "int64_t", "double"};
            if (from == to || (from == kNullCppType && to == "std::string")) {
                return true;
            }
            if (const std::optional<std::string_view> toValue = optionalValueCppType(to)) {
                return convertsImplicitly(optionalValueCppType(from).value_or(from), *toValue);
            }
            const auto arithmetic = [](std::string_view cppType) {
                return std::find(kArithmeticTypes.begin(), kArithmeticTypes.end(), cppType) != kArithmeticTypes.end();
            };
            return arithmetic(from) && arithmetic(to);
        }

        /**
         *  Whether the value of `expression`, read back as `cppType` in its arm, comes back whole as
         *  `commonCppType`, the type of the column of the common row: a narrower arithmetic type
         *  does, and so does an integer literal 0 or 1 read as a `bool`, while `2` read as a `bool`
         *  comes back as 1 and an `int64_t` read as an `int` loses its upper half. A NULL comes back
         *  as the NULL of whatever `std::optional` it is read as.
         */
        bool readsBackWhole(const AstNode& expression, std::string_view cppType, std::string_view commonCppType) {
            static constexpr std::array<std::string_view, 4> kRankedTypes{"bool", "int", "int64_t", "double"};
            if (cppType == kNullCppType) {
                return optionalValueCppType(commonCppType).has_value();
            }
            cppType = optionalValueCppType(cppType).value_or(cppType);
            commonCppType = optionalValueCppType(commonCppType).value_or(commonCppType);
            if (cppType == commonCppType) {
                return true;
            }
            const auto ranked = std::find(kRankedTypes.begin(), kRankedTypes.end(), cppType);
            const auto commonRanked = std::find(kRankedTypes.begin(), kRankedTypes.end(), commonCppType);
            if (ranked == kRankedTypes.end() || commonRanked == kRankedTypes.end()) {
                return false;
            }
            if (ranked < commonRanked) {
                return true;
            }
            auto* integerLiteral = dynamic_cast<const IntegerLiteralNode*>(&generatedOperandNode(expression));
            if (commonCppType != "bool" || !integerLiteral || isHexadecimalIntegerLiteral(integerLiteral->value)) {
                return false;
            }
            std::string digits = withoutDigitSeparators(integerLiteral->value);
            digits.erase(0, std::min(digits.find_first_not_of('0'), digits.size()));
            return digits.empty() || digits == "1";
        }

        /**
         *  `std::common_type` of the `std::tuple` rows of the arms, in the C++20 sqlite_orm is built
         *  with, where it is the type of `false ? row1 : row2`: one row has to convert to the other
         *  implicitly, column by column, and the other must not convert back, or the conditional is
         *  ambiguous. `std::tuple<bool, int>` and `std::tuple<int, int>` convert both ways, and so
         *  have no common type at all; `std::tuple<int, int>` converts to
         *  `std::tuple<std::optional<bool>, std::optional<int64_t>>` and not back, which is then the
         *  common type. More arms fold from the left, as `std::common_type` does.
         */
        std::optional<std::vector<std::string>> commonRowCppType(const std::vector<std::vector<std::string>>& rows) {
            std::vector<std::string> commonRow = rows.front();
            for (const auto& row: rows) {
                if (row == commonRow) {
                    continue;
                }
                bool rowConvertsToCommon = true;
                bool commonConvertsToRow = true;
                for (size_t columnIndex = 0; columnIndex < row.size(); ++columnIndex) {
                    rowConvertsToCommon =
                        rowConvertsToCommon && convertsImplicitly(row[columnIndex], commonRow[columnIndex]);
                    commonConvertsToRow =
                        commonConvertsToRow && convertsImplicitly(commonRow[columnIndex], row[columnIndex]);
                }
                if (rowConvertsToCommon == commonConvertsToRow) {
                    return std::nullopt;
                }
                if (commonConvertsToRow) {
                    commonRow = row;
                }
            }
            return commonRow;
        }

    }  // namespace

    std::optional<std::string> literalArmCppType(const AstNode& expression) {
        if (std::optional<std::string> cppType = literalResultCppType(expression)) {
            return cppType;
        }
        if (dynamic_cast<const StringLiteralNode*>(&generatedOperandNode(expression))) {
            return "std::string";
        }
        return std::nullopt;
    }

    std::optional<std::string> iifResultCppType(const AstNode& expression,
                                                const ReferencedColumnResolver& resolveColumn,
                                                const CodeGeneratorContext& context) {
        const auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedOperandNode(expression));
        if (!functionCall || functionCall->arguments.size() != 3u) {
            return std::nullopt;
        }
        const std::string functionLower = toLowerAscii(functionCall->name);
        if (functionLower != "iif" && functionLower != "if") {
            return std::nullopt;
        }
        return armResultCppType(expression, resolveColumn, context);
    }

    namespace {

        /**
         *  The arms of a compound CTE body and the result columns each of them generates, every star
         *  it keeps spelled out. Nothing where an arm is no plain SELECT, where there is one arm only,
         *  or where the arms disagree on how many columns they carry.
         */
        std::optional<std::pair<std::vector<const SelectNode*>, std::vector<std::vector<SelectColumn>>>>
        cteBodyArmColumns(const CompoundSelectNode& compoundNode, const CodeGeneratorContext& context) {
            std::vector<const SelectNode*> arms;
            for (const auto& select: compoundNode.selects) {
                auto* armSelect = dynamic_cast<const SelectNode*>(select.get());
                if (!armSelect) {
                    return std::nullopt;
                }
                arms.push_back(armSelect);
            }
            if (arms.size() < 2u) {
                return std::nullopt;
            }
            std::vector<std::vector<SelectColumn>> armColumns;
            for (const auto* arm: arms) {
                auto columns = starSpelledOutResultColumns(context, *arm);
                if (!columns || (!armColumns.empty() && columns->size() != armColumns.front().size())) {
                    return std::nullopt;
                }
                armColumns.push_back(std::move(*columns));
            }
            return std::make_pair(std::move(arms), std::move(armColumns));
        }

        /**
         *  What `answer` says of `expression` in an arm of a compound CTE body, its references
         *  resolved over the arm's own FROM as the widening of a compound the caller reads resolves
         *  them. An arm with no FROM names no scope, and its references are read over the one the
         *  context stands in.
         */
        template<class Answer>
        std::optional<std::string> answerOverCteBodyArm(const SelectNode& arm,
                                                        const AstNode& expression,
                                                        const CodeGeneratorContext& context,
                                                        const Answer& answer) {
            std::optional<SelectScopeColumns> scope;
            ReferencedColumnResolver resolveColumn = [&context](const AstNode& argument) {
                return context.findReferencedColumn(argument);
            };
            if (!arm.fromClause.empty()) {
                scope.emplace(arm, context);
                resolveColumn = scope->fieldResolver();
            }
            return answer(expression, resolveColumn);
        }

        /**
         *  The type an arm of a compound CTE body reads `expression` back through, typed over the
         *  arm's own FROM as the widening of a compound the caller reads types it (`armRowCppType`).
         */
        std::optional<std::string>
        cteBodyArmCppType(const SelectNode& arm, const AstNode& expression, const CodeGeneratorContext& context) {
            return answerOverCteBodyArm(
                arm,
                expression,
                context,
                [&context](const AstNode& armExpression, const ReferencedColumnResolver& resolveColumn) {
                    return armRowCppType(armExpression, resolveColumn, context);
                });
        }

        /**
         *  The type of the value SQLite computes for `expression` in an arm of a compound CTE body,
         *  the value type of an `std::optional`, where a column the driving arm gives a NULL reads it
         *  back: the type the arm reads it back through (`armRowCppType`), and where the arm names
         *  none the value a call sqlite_orm types an `std::unique_ptr` holds — `max(x)` over an
         *  INTEGER `x` is an `int64_t` —, the one a COALESCE, IFNULL or NULLIF reduces its arguments
         *  to — `coalesce(z, 'd')` over a TEXT `z` is an `std::string` —, the `std::vector<char>` of
         *  a blob literal, and the one result column of a scalar subquery. A NULL is an
         *  `std::nullptr_t`.
         */
        std::optional<std::string> armNullColumnValueCppType(const AstNode& expression,
                                                             const ReferencedColumnResolver& resolveColumn,
                                                             const CodeGeneratorContext& context) {
            if (std::optional<std::string> cppType = armRowCppType(expression, resolveColumn, context)) {
                return std::string(optionalValueCppType(*cppType).value_or(*cppType));
            }
            const AstNode& generatedNode = generatedOperandNode(expression);
            if (dynamic_cast<const BlobLiteralNode*>(&generatedNode)) {
                return "std::vector<char>";
            }
            if (auto* subquery = dynamic_cast<const SubqueryNode*>(&generatedNode)) {
                return answerOverScalarSubquery(
                    *subquery,
                    resolveColumn,
                    context,
                    std::optional<std::string>(),
                    [&](const AstNode& nestedColumn, const ReferencedColumnResolver& nestedResolver) {
                        return armNullColumnValueCppType(nestedColumn, nestedResolver, context);
                    });
            }
            auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedNode);
            if (!functionCall) {
                return std::nullopt;
            }
            if (std::string valueType = uniquePointerCallValueType(*functionCall, resolveColumn); !valueType.empty()) {
                return valueType;
            }
            if (std::string valueType = functionCallReducedValueType(*functionCall, resolveColumn);
                !valueType.empty()) {
                return valueType;
            }
            return std::nullopt;
        }

        /**
         *  Whether an arm reads `expression` back through the `std::unique_ptr` sqlite_orm types a
         *  call such as `max(x)` or `sum(a)` as, which is no type `armRowCppType` names: the call
         *  itself, and a scalar subquery of one, `(SELECT max(x) FROM u)`.
         */
        bool armReadsUniquePointer(const AstNode& expression,
                                   const ReferencedColumnResolver& resolveColumn,
                                   const CodeGeneratorContext& context) {
            if (armRowCppType(expression, resolveColumn, context)) {
                return false;
            }
            const AstNode& generatedNode = generatedOperandNode(expression);
            if (auto* subquery = dynamic_cast<const SubqueryNode*>(&generatedNode)) {
                return answerOverScalarSubquery(
                    *subquery,
                    resolveColumn,
                    context,
                    false,
                    [&](const AstNode& nestedColumn, const ReferencedColumnResolver& nestedResolver) {
                        return armReadsUniquePointer(nestedColumn, nestedResolver, context);
                    });
            }
            auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedNode);
            return functionCall && !uniquePointerCallValueType(*functionCall, resolveColumn).empty();
        }

        /**
         *  The type the `std::unique_ptr` an arm reads `expression` back through holds — see
         *  `uniquePointerCallPointeeCppType` —, through a scalar subquery of the call too, and
         *  nothing where the arm reads no such pointer or its type is not known here.
         */
        std::optional<std::string> armUniquePointerCppType(const AstNode& expression,
                                                           const ReferencedColumnResolver& resolveColumn,
                                                           const CodeGeneratorContext& context) {
            if (armRowCppType(expression, resolveColumn, context)) {
                return std::nullopt;
            }
            const AstNode& generatedNode = generatedOperandNode(expression);
            if (auto* subquery = dynamic_cast<const SubqueryNode*>(&generatedNode)) {
                return answerOverScalarSubquery(
                    *subquery,
                    resolveColumn,
                    context,
                    std::optional<std::string>(),
                    [&](const AstNode& nestedColumn, const ReferencedColumnResolver& nestedResolver) {
                        return armUniquePointerCppType(nestedColumn, nestedResolver, context);
                    });
            }
            auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedNode);
            if (!functionCall) {
                return std::nullopt;
            }
            std::string pointeeType = uniquePointerCallPointeeCppType(*functionCall, resolveColumn);
            return pointeeType.empty() ? std::nullopt : std::optional<std::string>(std::move(pointeeType));
        }

        /**
         *  `armNullColumnValueCppType` of `expression` in an arm of a compound CTE body, typed over
         *  the arm's own FROM.
         */
        std::optional<std::string>
        cteBodyArmNullCppType(const SelectNode& arm, const AstNode& expression, const CodeGeneratorContext& context) {
            return answerOverCteBodyArm(
                arm,
                expression,
                context,
                [&context](const AstNode& armExpression, const ReferencedColumnResolver& resolveColumn) {
                    return armNullColumnValueCppType(armExpression, resolveColumn, context);
                });
        }

        /**
         *  The type of the values SQLite computes for `expression` in an arm of a compound CTE body,
         *  the value type of an `std::optional`: the type the arm reads it back through
         *  (`cteBodyArmCppType`), except for an arithmetic operator over integers, which sqlite_orm
         *  types `double` but SQLite answers with an integer: `n + 1` over an `int` `n` is an
         *  `int`, and `a / 2` over an INTEGER `a` an `int64_t`. A `bool` takes part as the 0 or 1
         *  it holds, an `int`. Over a REAL it is a `double`, and over an operand of no type named,
         *  nullopt.
         */
        std::optional<std::string>
        cteBodyArmValueCppType(const SelectNode& arm, const AstNode& expression, const CodeGeneratorContext& context) {
            if (const auto* binaryOperator =
                    dynamic_cast<const BinaryOperatorNode*>(&generatedOperandNode(expression))) {
                switch (binaryOperator->binaryOperator) {
                    case BinaryOperator::add:
                    case BinaryOperator::subtract:
                    case BinaryOperator::multiply:
                    case BinaryOperator::divide:
                    case BinaryOperator::modulo: {
                        std::optional<std::string> lhs = cteBodyArmValueCppType(arm, *binaryOperator->lhs, context);
                        std::optional<std::string> rhs = cteBodyArmValueCppType(arm, *binaryOperator->rhs, context);
                        const auto integer = [](const std::optional<std::string>& cppType) {
                            return cppType == "bool" || cppType == "int" || cppType == "int64_t";
                        };
                        if (integer(lhs) && integer(rhs)) {
                            return commonArithmeticCppType({lhs == "bool" ? "int" : lhs, rhs == "bool" ? "int" : rhs});
                        }
                        if (lhs == "double" || rhs == "double") {
                            return "double";
                        }
                        // An operand of no type named leaves SQLite's answer unknown.
                        return std::nullopt;
                    }
                    default:
                        break;
                }
            }
            const std::optional<std::string> cppType = cteBodyArmCppType(arm, expression, context);
            if (!cppType) {
                return std::nullopt;
            }
            return std::string(optionalValueCppType(*cppType).value_or(*cppType));
        }

    }  // namespace

    CteDrivingNullColumns cteDrivingNullColumns(const CompoundSelectNode& compoundNode,
                                                const CodeGeneratorContext& context) {
        CteDrivingNullColumns nullColumns;
        const auto armsAndColumns = cteBodyArmColumns(compoundNode, context);
        if (!armsAndColumns) {
            return nullColumns;
        }
        const auto& [arms, armColumns] = *armsAndColumns;
        const size_t columnCount = armColumns.front().size();
        std::vector<std::optional<std::string>> nullColumnCppTypes(columnCount);
        bool typesSomeColumn = false;
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            const AstNode& drivingValue = generatedOperandNode(*armColumns.front().at(columnIndex).expression);
            if (!dynamic_cast<const NullLiteralNode*>(&drivingValue)) {
                continue;
            }
            // The arms after the driving one are typed over their own FROM, as the widening of a
            // compound the caller reads types them; a NULL arm takes any type, and an arm with no
            // type named leaves the `nullptr` as written.
            std::vector<std::optional<std::string>> valueCppTypes;
            bool everyArmTyped = true;
            for (size_t armIndex = 1; armIndex < arms.size(); ++armIndex) {
                const std::optional<std::string> cppType =
                    cteBodyArmNullCppType(*arms[armIndex], *armColumns[armIndex].at(columnIndex).expression, context);
                everyArmTyped = everyArmTyped && cppType.has_value();
                if (!cppType || *cppType != kNullCppType) {
                    valueCppTypes.push_back(cppType);
                }
            }
            if (valueCppTypes.empty()) {
                continue;
            }
            if (everyArmTyped) {
                const bool sameTypeEverywhere =
                    std::all_of(valueCppTypes.begin(), valueCppTypes.end(), [&](const auto& cppType) {
                        return cppType == valueCppTypes.front();
                    });
                nullColumnCppTypes[columnIndex] =
                    sameTypeEverywhere ? valueCppTypes.front() : commonArithmeticCppType(valueCppTypes);
            }
            if (nullColumnCppTypes[columnIndex]) {
                typesSomeColumn = true;
            } else {
                nullColumns.untypedNulls.push_back(&drivingValue);
            }
        }
        if (typesSomeColumn) {
            nullColumns.cppTypes = std::move(nullColumnCppTypes);
        }
        return nullColumns;
    }

    CteDrivingWidenedColumns cteDrivingWidenedColumns(const CompoundSelectNode& compoundNode,
                                                      const CodeGeneratorContext& context) {
        const auto armsAndColumns = cteBodyArmColumns(compoundNode, context);
        if (!armsAndColumns) {
            return {};
        }
        const auto& [arms, armColumns] = *armsAndColumns;
        const size_t columnCount = armColumns.front().size();
        // The driving arm is read back as the type sqlite_orm gives it, which is the type of the
        // column of the CTE: `a + 1` is a `double` there, whatever SQLite computes. Where it names
        // none, the column is typed by the value SQLite computes, as a NULL driving arm types the
        // arms after it: `coalesce(a, 1)` over a nullable INTEGER `a` is an `int64_t`, which the
        // `std::optional` sqlite_orm gives it holds (card 771).
        std::vector<std::optional<std::string>> drivingCppTypes;
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            const AstNode& drivingValue = *armColumns.front().at(columnIndex).expression;
            std::optional<std::string> cppType = cteBodyArmCppType(*arms.front(), drivingValue, context);
            if (!cppType && !dynamic_cast<const NullLiteralNode*>(&generatedOperandNode(drivingValue))) {
                if (const std::optional<std::string> valueCppType =
                        cteBodyArmNullCppType(*arms.front(), drivingValue, context)) {
                    cppType = "std::optional<" + *valueCppType + ">";
                }
            }
            drivingCppTypes.push_back(std::move(cppType));
        }
        // An arm of a recursive CTE reads the rows the CTE has so far, which hold what the driving
        // arm gives first: `n` of `SELECT 1 UNION ALL SELECT n + 1 FROM c` is the `int` of the 1.
        // The CTE has no fields of its own yet, so the arms are typed over a context that holds
        // them as the driving arm types them.
        const std::string& cteKey = context.anchorCteKey;
        const bool readsItself = std::any_of(arms.begin() + 1, arms.end(), [&](const SelectNode* arm) {
            return std::any_of(arm->fromClause.begin(), arm->fromClause.end(), [&](const FromClauseItem& item) {
                return !item.table.derivedSelect && normalizeSqlIdentifier(item.table.tableName) == cteKey;
            });
        });
        std::optional<CodeGeneratorContext> recursiveContext;
        const auto namesIterator = context.cteResultColumnNamesByTableKey.find(cteKey);
        if (readsItself && namesIterator != context.cteResultColumnNamesByTableKey.end() &&
            namesIterator->second.size() == columnCount) {
            recursiveContext.emplace(context);
            for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
                const std::string& columnName = namesIterator->second[columnIndex];
                const std::string columnKey = cteKey + "|" + columnName;
                if (drivingCppTypes[columnIndex] && *drivingCppTypes[columnIndex] != kNullCppType) {
                    recursiveContext->cteColumnFields[columnKey] =
                        SourceTableColumn{columnName,
                                          std::string(optionalValueCppType(*drivingCppTypes[columnIndex])
                                                          .value_or(*drivingCppTypes[columnIndex]))};
                } else {
                    recursiveContext->cteColumnFields.erase(columnKey);
                }
            }
        }
        const CodeGeneratorContext& armContext = recursiveContext ? *recursiveContext : context;
        CteDrivingWidenedColumns widenedColumns;
        std::vector<std::optional<std::string>> widenedColumnCppTypes(columnCount);
        std::vector<std::optional<std::string>> readBackColumnCppTypes(columnCount);
        bool widensSomeColumn = false;
        bool readsBackSomeColumn = false;
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            // A NULL the driving arm gives is typed by the arms after it already
            // (`cteDrivingNullColumns`).
            const AstNode& drivingValue = generatedOperandNode(*armColumns.front().at(columnIndex).expression);
            const std::optional<std::string>& drivingCppType = drivingCppTypes[columnIndex];
            if (!drivingCppType || dynamic_cast<const NullLiteralNode*>(&drivingValue)) {
                continue;
            }
            // A column reference and a CAST give the column of the CTE an affinity, which IFNULL
            // would drop: they are widened where the column is read back.
            const bool keepsAffinity = dynamic_cast<const ColumnRefNode*>(&drivingValue) ||
                                       dynamic_cast<const QualifiedColumnRefNode*>(&drivingValue) ||
                                       dynamic_cast<const CastNode*>(&drivingValue);
            // A literal arm after one of an arithmetic or TEXT type is bound by sqlite_orm, which takes
            // that affinity away in sqlite3 3.45 and later (`CteBodyLiteralArms`). A blob column has
            // no affinity to lose, and a TEXT one loses it to the numeric literal SQLite reads in its
            // place all the same.
            const std::string drivingValueCppType{optionalValueCppType(*drivingCppType).value_or(*drivingCppType)};
            if (keepsAffinity && drivingValueCppType == "std::string") {
                for (size_t armIndex = 1; armIndex < arms.size(); ++armIndex) {
                    const AstNode& armValue = *armColumns[armIndex].at(columnIndex).expression;
                    const AstNode& generatedValue = generatedOperandNode(armValue);
                    if (dynamic_cast<const StringLiteralNode*>(&generatedValue)) {
                        widenedColumns.literalArms.strings.insert(&armValue);
                    } else if (dynamic_cast<const NullLiteralNode*>(&generatedValue)) {
                        widenedColumns.literalArms.nullCasts.emplace(&armValue, drivingValueCppType);
                    } else if (dynamic_cast<const BlobLiteralNode*>(&generatedValue)) {
                        widenedColumns.literalArms.textBlobs.insert(&armValue);
                    }
                }
            } else if (keepsAffinity && drivingValueCppType != "std::vector<char>") {
                for (size_t armIndex = 1; armIndex < arms.size(); ++armIndex) {
                    const AstNode& armValue = *armColumns[armIndex].at(columnIndex).expression;
                    const AstNode& generatedValue = generatedOperandNode(armValue);
                    if (!generatesBoundValue(generatedValue) ||
                        dynamic_cast<const StringLiteralNode*>(&generatedValue)) {
                        continue;
                    }
                    if (dynamic_cast<const NullLiteralNode*>(&generatedValue)) {
                        widenedColumns.literalArms.nullCasts.emplace(&armValue, drivingValueCppType);
                    } else if (dynamic_cast<const BlobLiteralNode*>(&generatedValue)) {
                        widenedColumns.literalArms.blobs.insert(&armValue);
                    } else {
                        widenedColumns.literalArms.arithmetic.insert(&armValue);
                    }
                }
            }
            // The arms after it are typed by the values SQLite computes for them over their own
            // FROM; a NULL arm takes any type, and an arm with no type named, or one of no
            // arithmetic type, leaves the column as written.
            std::vector<std::optional<std::string>> valueCppTypes{
                std::string(optionalValueCppType(*drivingCppType).value_or(*drivingCppType))};
            std::vector<std::pair<const AstNode*, std::string>> armValues;
            bool everyArmTyped = true;
            for (size_t armIndex = 1; armIndex < arms.size() && everyArmTyped; ++armIndex) {
                const AstNode& armValue = *armColumns[armIndex].at(columnIndex).expression;
                const std::optional<std::string> cppType =
                    cteBodyArmValueCppType(*arms[armIndex], armValue, armContext);
                everyArmTyped = cppType.has_value();
                if (cppType && *cppType != kNullCppType) {
                    valueCppTypes.push_back(cppType);
                    armValues.emplace_back(&armValue, *cppType);
                }
            }
            if (!everyArmTyped) {
                continue;
            }
            // An arm whose values the type of the driving arm holds whole needs no widening: the 1
            // of `a > 1 UNION ALL SELECT 1` is read back as the `true` it compares equal to.
            const bool narrowsSomeArm = std::any_of(armValues.begin(), armValues.end(), [&](const auto& armValue) {
                return !readsBackWhole(*armValue.first, armValue.second, *valueCppTypes.front());
            });
            // The driving arm keeps the `std::optional` it reads a NULL back through.
            const std::optional<std::string> commonCppType = commonArithmeticCppType(valueCppTypes);
            if (narrowsSomeArm && commonCppType && *commonCppType != *valueCppTypes.front()) {
                std::string widenedCppType =
                    optionalValueCppType(*drivingCppType) ? "std::optional<" + *commonCppType + ">" : *commonCppType;
                if (keepsAffinity) {
                    readBackColumnCppTypes[columnIndex] = std::move(widenedCppType);
                    readsBackSomeColumn = true;
                } else {
                    widenedColumnCppTypes[columnIndex] = std::move(widenedCppType);
                    widensSomeColumn = true;
                }
            }
        }
        if (widensSomeColumn) {
            widenedColumns.cppTypes = std::move(widenedColumnCppTypes);
        }
        if (readsBackSomeColumn) {
            widenedColumns.readBackCppTypes = std::move(readBackColumnCppTypes);
        }
        return widenedColumns;
    }

    std::optional<std::string> cteColumnReadBackCppType(const CodeGeneratorContext& context, const AstNode& column) {
        if (context.cteColumnReadBackCppTypes.empty()) {
            return std::nullopt;
        }
        const auto reference = context.cteColumnReference(column);
        if (!reference) {
            return std::nullopt;
        }
        const auto iterator =
            context.cteColumnReadBackCppTypes.find(reference->first + "|" + normalizeSqlIdentifier(reference->second));
        return iterator != context.cteColumnReadBackCppTypes.end() ? std::optional{iterator->second} : std::nullopt;
    }

    std::optional<std::string> resultColumnReadBackCppType(CodeGeneratorContext& context, const AstNode& column) {
        std::optional<std::string> readBackCppType = cteColumnReadBackCppType(context, column);
        if (readBackCppType) {
            context.recordComment(sourceSpanComment(kCommentCteCompoundReadBackColumn, column));
        }
        return readBackCppType;
    }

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
        // The columns each arm generates: a `*` over a join, or over the right side of a LEFT JOIN,
        // stands for the columns it reads (`selectResultColumns`). A star an arm keeps is spelled
        // out here as well, since a column it stands for may need the widening another arm gives
        // the same column — `u.* FROM t LEFT JOIN u UNION ALL * FROM u` reads the NULL of the first
        // arm through the `int64_t` field of the second (card 729). The arm spells it out the same
        // way where the compound widens any column, and keeps `asterisk<U>()` where it does not.
        std::vector<std::vector<SelectColumn>> armColumns;
        armColumns.reserve(arms.size());
        bool someArmKeepsStar = false;
        for (const auto* arm: arms) {
            std::vector<CodegenWarning> ignoredWarnings;
            armColumns.push_back(selectResultColumns(context, *arm, ignoredWarnings));
            someArmKeepsStar =
                someArmKeepsStar ||
                std::any_of(armColumns.back().begin(), armColumns.back().end(), [](const SelectColumn& column) {
                    return !column.expression || dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
                });
        }
        if (someArmKeepsStar) {
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                auto columns = starSpelledOutResultColumns(context, *arms[armIndex]);
                if (!columns) {
                    return {};
                }
                armColumns[armIndex] = std::move(*columns);
            }
        }
        const size_t columnCount = armColumns.front().size();
        for (const auto& columns: armColumns) {
            if (columns.size() != columnCount) {
                return {};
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
                // A column of a CTE the arm reads is typed by the field the body writes for it,
                // which the resolver of the scope answers only for a CTE a LEFT JOIN brings in
                // (card 739).
                armScopes.push_back(std::make_unique<SelectScopeColumns>(*arm, context));
                armResolvers.push_back(armScopes.back()->fieldResolver());
                armNullExtensions.push_back(armScopes.back()->nullExtension());
            }
        }
        std::vector<ResultColumnWidening> widenedColumns(columnCount);
        // A star kept by an arm stays `asterisk<U>()` where no column is widened, as it was
        // written: the struct reads the row whole, and spelling it out would change nothing read.
        const auto settledWidening = [&]() -> std::vector<ResultColumnWidening> {
            const bool widensSomeColumn =
                std::any_of(widenedColumns.begin(), widenedColumns.end(), [](const ResultColumnWidening& widening) {
                    return widening != ResultColumnWidening{};
                });
            if (someArmKeepsStar && !widensSomeColumn) {
                return {};
            }
            return widenedColumns;
        };
        // The type each arm reads each column back through before any widening, where it can be
        // named, and the columns of arms of different types some arm needs widened, with the
        // common type of their arms.
        std::vector<std::vector<std::optional<std::string>>> columnArmCppTypes(columnCount);
        std::vector<std::pair<size_t, std::string>> mixedColumns;
        const SelectNode& leadingArm = *arms.front();
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            const AstNode& leadingExpression = *armColumns.front().at(columnIndex).expression;
            std::vector<std::optional<std::string>> armCppTypes;
            armCppTypes.reserve(arms.size());
            bool everyArmNeedsIntegerCast = true;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const AstNode& columnExpression = *armColumns[armIndex].at(columnIndex).expression;
                armCppTypes.push_back(armRowCppType(columnExpression, armResolvers[armIndex], context));
                columnArmCppTypes[columnIndex].push_back(armCppTypes.back());
                everyArmNeedsIntegerCast = everyArmNeedsIntegerCast && selectResultNeedsIntegerCast(columnExpression);
            }
            // A row id is named `int64_t` here like an INTEGER field, but sqlite_orm reads
            // `rowid<T>()` back as SQLite's `sqlite_int64`, a `long long`, and the field as an
            // `int64_t`, a `long` on Linux. The `std::optional` of either converts to the other, and
            // so does an `std::tuple` row holding either, so `u.rowid UNION ALL u.x` widened in both
            // arms, or `t.rowid, 1 UNION ALL t.n, 1` as it is, has no common type. Beside such a
            // field a row id is read through `cast<int64_t>(...)`, the type it is named here, which
            // keeps a row id and its NULL alike, and so does a call over a row id, cast whole. So is
            // an integer literal past `int`: `3000000000` is a `long` on macOS too, where `int64_t`
            // is a `long long`.
            std::vector<bool> armsReadDistinctInt64Type;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                armsReadDistinctInt64Type.push_back(
                    armCppTypes[armIndex] == "int64_t" &&
                    armReadsDistinctInt64Type(*armColumns[armIndex].at(columnIndex).expression,
                                              armResolvers[armIndex],
                                              context));
            }
            bool someArmReadsIntegerField = false;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                someArmReadsIntegerField = someArmReadsIntegerField ||
                                           (armCppTypes[armIndex] == "int64_t" && !armsReadDistinctInt64Type[armIndex]);
            }
            for (size_t armIndex = 0; someArmReadsIntegerField && armIndex < arms.size(); ++armIndex) {
                if (armsReadDistinctInt64Type[armIndex]) {
                    widenedColumns[columnIndex].integerCastArms.push_back(arms[armIndex]);
                }
            }
            // An `std::unique_ptr` meets no other type in `std::common_type`, not even an
            // `std::optional` of the value it holds, so `sum(a) FILTER (WHERE a > 1) UNION ALL a > 1`
            // did not compile (card 747). Where the arms are not all one type, every arm not already
            // the `std::optional` of the common type of their values is read through
            // `ifnull<std::optional<T>>(expr, nullptr)`, which keeps the value and its NULL: the
            // `std::optional<int64_t>` of the `int64_t` SQLite sums an INTEGER to and the `bool` of
            // `a > 1`. Values of no common arithmetic type, nor all text, leave the column as written.
            std::vector<bool> armsReadUniquePointer;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                armsReadUniquePointer.push_back(armReadsUniquePointer(*armColumns[armIndex].at(columnIndex).expression,
                                                                      armResolvers[armIndex],
                                                                      context));
            }
            const bool someArmReadsUniquePointer =
                std::find(armsReadUniquePointer.begin(), armsReadUniquePointer.end(), true) !=
                armsReadUniquePointer.end();
            const bool sameArmEverywhere = [&]() {
                for (size_t armIndex = 1; armIndex < arms.size(); ++armIndex) {
                    if (arms[armIndex]->fromClause != leadingArm.fromClause ||
                        *armColumns[armIndex].at(columnIndex).expression != leadingExpression) {
                        return false;
                    }
                }
                return true;
            }();
            if (someArmReadsUniquePointer && !sameArmEverywhere) {
                std::vector<std::optional<std::string>> valueCppTypes;
                bool everyValueTyped = true;
                bool everyValueText = true;
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    std::optional<std::string> valueCppType =
                        armNullColumnValueCppType(*armColumns[armIndex].at(columnIndex).expression,
                                                  armResolvers[armIndex],
                                                  context);
                    everyValueTyped = everyValueTyped && valueCppType.has_value();
                    if (valueCppType && *valueCppType != kNullCppType) {
                        everyValueText = everyValueText && *valueCppType == "std::string";
                        valueCppTypes.push_back(std::move(valueCppType));
                    }
                }
                const std::optional<std::string> commonCppType =
                    !everyValueTyped || valueCppTypes.empty()
                        ? std::nullopt
                        : (everyValueText ? std::optional<std::string>("std::string")
                                          : commonArithmeticCppType(valueCppTypes));
                // `max(a) UNION ALL min(a)` is one `std::unique_ptr<std::optional<int64_t>>` in both
                // arms already, while `sum(a) UNION ALL max(a)` holds a `double` in one pointer and
                // the field of `a` in the other, and `max(a) UNION ALL max(x)` two fields apart.
                std::vector<std::optional<std::string>> pointerCppTypes;
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    pointerCppTypes.push_back(armUniquePointerCppType(*armColumns[armIndex].at(columnIndex).expression,
                                                                      armResolvers[armIndex],
                                                                      context));
                }
                const bool everyArmOneUniquePointer =
                    pointerCppTypes.front().has_value() &&
                    std::all_of(pointerCppTypes.begin(), pointerCppTypes.end(), [&](const auto& cppType) {
                        return cppType == pointerCppTypes.front();
                    });
                if (commonCppType && !everyArmOneUniquePointer) {
                    ResultColumnWidening& widening = widenedColumns[columnIndex];
                    widening = ResultColumnWidening{};
                    widening.ifnullCppType = "std::optional<" + *commonCppType + ">";
                    for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                        if (armCppTypes[armIndex] != widening.ifnullCppType) {
                            widening.ifnullArms.push_back(arms[armIndex]);
                        }
                        columnArmCppTypes[columnIndex][armIndex] = widening.ifnullCppType;
                    }
                }
                continue;
            }
            const bool everyArmTyped = std::all_of(armCppTypes.begin(), armCppTypes.end(), [](const auto& cppType) {
                return cppType.has_value();
            });
            if (!everyArmTyped) {
                // Where no type can be named here — a call sqlite_orm types as one of its arguments,
                // a column the scope does not resolve — an arm spelling the same expression over the
                // same sources is generated as the same code, and so comes out as the same type
                // whatever it is.
                bool sameExpressionEverywhere = true;
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    sameExpressionEverywhere = sameExpressionEverywhere &&
                                               arms[armIndex]->fromClause == leadingArm.fromClause &&
                                               *armColumns[armIndex].at(columnIndex).expression == leadingExpression;
                }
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
            // A NULL arm is read back through the type of the arms beside it, which it has to
            // convert to: `'q' UNION ALL NULL` is the `std::string` of the arm `'q'`, and reads the
            // NULL back as the empty string. Only the arms of a value are typed against each other
            // then, and the NULL needs the widening as much as a column the arm may answer NULL in.
            std::vector<std::optional<std::string>> valueCppTypes;
            std::copy_if(armCppTypes.begin(),
                         armCppTypes.end(),
                         std::back_inserter(valueCppTypes),
                         [](const auto& cppType) {
                             return cppType != kNullCppType;
                         });
            if (valueCppTypes.empty()) {
                continue;
            }
            const bool someArmReadsNull = valueCppTypes.size() != armCppTypes.size();
            const bool sameTypeEverywhere =
                std::all_of(valueCppTypes.begin(), valueCppTypes.end(), [&](const auto& cppType) {
                    return cppType == valueCppTypes.front();
                });
            // The type the compound reads the column back through, which is the type the arms that
            // carry it move to `std::optional` of. The other arms stay as they are: an arm
            // `std::optional<int>` and an arm `bool` still meet at `std::optional<int>`, while an
            // `std::optional<bool>` beside it has no common type at all. A `nullptr` converts to an
            // `std::string` and to no number, so a NULL arm beside numbers is read through
            // `cast<std::optional<T>>(nullptr)`, T the type of the column, which the arms of a
            // value convert to as they are: `1 UNION ALL NULL` meets at `std::optional<int>`, and
            // `u.x UNION ALL NULL UNION ALL t.a` at the `std::optional<int64_t>` of `t.a`.
            const std::optional<std::string> widenedCppType =
                sameTypeEverywhere ? valueCppTypes.front() : commonArithmeticCppType(valueCppTypes);
            const bool castsNullArms =
                someArmReadsNull && (!widenedCppType || !convertsImplicitly(kNullCppType, *widenedCppType));
            if (castsNullArms) {
                std::vector<std::optional<std::string>> plainValueCppTypes;
                for (const auto& cppType: valueCppTypes) {
                    plainValueCppTypes.emplace_back(optionalValueCppType(*cppType).value_or(*cppType));
                }
                const std::optional<std::string> nullValueCppType = commonArithmeticCppType(plainValueCppTypes);
                if (!nullValueCppType) {
                    continue;
                }
                widenedColumns[columnIndex].nullCastCppType = "std::optional<" + *nullValueCppType + ">";
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    if (armCppTypes[armIndex] == kNullCppType) {
                        widenedColumns[columnIndex].nullCastArms.push_back(arms[armIndex]);
                    }
                }
            }
            if (!widenedCppType) {
                continue;
            }
            if (sameTypeEverywhere) {
                // Every arm is a bitwise operator here, so every arm comes out `int` and every arm is
                // cast: the arms move to `int64_t` together and keep their common type.
                widenedColumns[columnIndex].integerCast = everyArmNeedsIntegerCast;
            }
            bool someArmNeedsWidening = someArmReadsNull && !castsNullArms && !optionalValueCppType(*widenedCppType);
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const AstNode& columnExpression = *armColumns[armIndex].at(columnIndex).expression;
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
            if (sameTypeEverywhere) {
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    if (armCppTypes[armIndex] == widenedCppType) {
                        widenedColumns[columnIndex].asOptionalArms.push_back(arms[armIndex]);
                    }
                }
            } else {
                mixedColumns.emplace_back(columnIndex, *widenedCppType);
            }
        }
        const auto widenMixedColumns = [&](const std::vector<std::string>& widenedCppTypes) {
            for (size_t mixedIndex = 0; mixedIndex < mixedColumns.size(); ++mixedIndex) {
                const size_t columnIndex = mixedColumns[mixedIndex].first;
                std::vector<const SelectNode*>& asOptionalArms = widenedColumns[columnIndex].asOptionalArms;
                asOptionalArms.clear();
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    if (columnArmCppTypes[columnIndex][armIndex] == widenedCppTypes[mixedIndex]) {
                        asOptionalArms.push_back(arms[armIndex]);
                    }
                }
            }
        };
        std::vector<std::string> commonCppTypes;
        for (const auto& [columnIndex, widenedCppType]: mixedColumns) {
            commonCppTypes.push_back(widenedCppType);
        }
        if (columnCount == 1) {
            widenMixedColumns(commonCppTypes);
            return settledWidening();
        }
        // Several columns are read back as `std::tuple` rows, which meet only where all the arms
        // convert to one of them (`commonRowCppType`), so each column picking the arms of its own
        // common type may leave none: `a > 1, a UNION ALL 1, 5` widening the `int` arm `1` reads
        // back `std::tuple<std::optional<int>, int>` beside `std::tuple<bool, std::optional<int64_t>>`,
        // and neither converts to the other. Then one arm is the row the others convert to, and its
        // type is what the column is widened to: `std::optional<bool>` takes the `1` and keeps the
        // NULL of `a > 1`. Where no arm is, the arms are cast to a common type further down.
        // The rows the arms read back as the columns are widened now, and the common row of them,
        // where every arm reads each column back whole through it.
        const auto armRows = [&]() -> std::optional<std::vector<std::vector<std::string>>> {
            std::vector<std::vector<std::string>> rows(arms.size());
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const auto armIn = [&](const std::vector<const SelectNode*>& listedArms) {
                    return std::find(listedArms.begin(), listedArms.end(), arms[armIndex]) != listedArms.end();
                };
                for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
                    const ResultColumnWidening& widening = widenedColumns[columnIndex];
                    if (widening.asOptionalAsPlainSelect) {
                        // The same expression over the same FROM in every arm, so the same type,
                        // whatever it is: no other type stands beside it in the column.
                        rows[armIndex].push_back("#" + std::to_string(columnIndex));
                        continue;
                    }
                    const std::optional<std::string>& cppType = columnArmCppTypes[columnIndex][armIndex];
                    if (!cppType) {
                        return std::nullopt;
                    }
                    std::string rowCppType = *cppType;
                    if (widening.integerCast) {
                        rowCppType = "int64_t";
                    } else if (armIn(widening.commonCastArms)) {
                        rowCppType = widening.commonCastCppType;
                    } else if (armIn(widening.nullCastArms)) {
                        rowCppType = widening.nullCastCppType;
                    }
                    if (armIn(widening.asOptionalArms)) {
                        rowCppType = "std::optional<" + rowCppType + ">";
                    }
                    rows[armIndex].push_back(std::move(rowCppType));
                }
            }
            return rows;
        };
        const auto columnReadsBackWhole = [&](const std::vector<std::vector<std::string>>& rows,
                                              const std::vector<std::string>& commonRow,
                                              size_t columnIndex) {
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                if (!readsBackWhole(*armColumns[armIndex].at(columnIndex).expression,
                                    rows[armIndex][columnIndex],
                                    commonRow.at(columnIndex))) {
                    return false;
                }
            }
            return true;
        };
        const auto rowsReadBackWhole = [&]() -> std::optional<std::vector<std::string>> {
            const auto rows = armRows();
            if (!rows) {
                return std::nullopt;
            }
            std::optional<std::vector<std::string>> commonRow = commonRowCppType(*rows);
            for (size_t columnIndex = 0; commonRow && columnIndex < columnCount; ++columnIndex) {
                if (!columnReadsBackWhole(*rows, *commonRow, columnIndex)) {
                    return std::nullopt;
                }
            }
            return commonRow;
        };
        const std::vector<ResultColumnWidening> widenedAsWritten = widenedColumns;
        if (mixedColumns.empty() && rowsReadBackWhole()) {
            return settledWidening();
        }
        const auto rowsMeetWidened = [&](const std::vector<std::string>& widenedCppTypes) {
            widenMixedColumns(widenedCppTypes);
            const std::optional<std::vector<std::string>> commonRow = rowsReadBackWhole();
            return commonRow && std::all_of(mixedColumns.begin(), mixedColumns.end(), [&](const auto& mixedColumn) {
                       return optionalValueCppType(commonRow->at(mixedColumn.first)).has_value();
                   });
        };
        if (!mixedColumns.empty()) {
            if (rowsMeetWidened(commonCppTypes)) {
                return settledWidening();
            }
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                std::vector<std::string> armCppTypes;
                for (const auto& [columnIndex, widenedCppType]: mixedColumns) {
                    armCppTypes.push_back(*columnArmCppTypes[columnIndex][armIndex]);
                }
                if (rowsMeetWidened(armCppTypes)) {
                    return settledWidening();
                }
            }
        }
        // Where no arm is that row, or the row it is narrows a column — `a > 1, a UNION ALL -1, 5`
        // meets at `std::tuple<bool, std::optional<int64_t>>` and reads the `-1` back as 1, and
        // `n, a > 1 UNION ALL a > 1, n` meets nowhere — the arms of a column of arithmetic types
        // are cast to the widest of them, which every arm then reads the column back as, the
        // `std::optional` of it where some arm answers NULL. The columns cast are the ones the
        // compound widens or narrows first, then every column whose arms differ.
        const auto columnArmsDiffer = [&](size_t columnIndex) {
            const auto& cppTypes = columnArmCppTypes[columnIndex];
            return std::any_of(cppTypes.begin(), cppTypes.end(), [&](const auto& cppType) {
                return cppType != cppTypes.front();
            });
        };
        const auto castToCommonType = [&](size_t columnIndex) {
            const std::vector<const SelectNode*>& nullCastArms = widenedColumns[columnIndex].nullCastArms;
            const auto castsNull = [&](size_t armIndex) {
                return std::find(nullCastArms.begin(), nullCastArms.end(), arms[armIndex]) != nullCastArms.end();
            };
            // A NULL arm cast to `std::optional<T>` keeps its cast, T the widest type of the arms of
            // a value, which the other arms are cast to: `NULL, 1 UNION ALL 2.5, NULL UNION ALL 3, 4.5`
            // reads `as_optional(cast<double>(3))` beside `cast<std::optional<double>>(nullptr)`,
            // where an `std::optional<int>` and an `std::optional<double>` would convert either way.
            std::vector<std::optional<std::string>> valueCppTypes;
            bool nullable = !nullCastArms.empty();
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const std::optional<std::string>& cppType = columnArmCppTypes[columnIndex][armIndex];
                if (cppType && castsNull(armIndex)) {
                    valueCppTypes.emplace_back();
                    continue;
                }
                if (!cppType || *cppType == kNullCppType) {
                    return false;
                }
                const std::optional<std::string_view> optionalValue = optionalValueCppType(*cppType);
                valueCppTypes.emplace_back(optionalValue.value_or(*cppType));
                nullable = nullable || optionalValue ||
                           resultNeedsAsOptional(*armColumns[armIndex].at(columnIndex).expression,
                                                 context,
                                                 armResolvers[armIndex],
                                                 armNullExtensions[armIndex]);
            }
            std::vector<std::optional<std::string>> castValueCppTypes;
            std::copy_if(valueCppTypes.begin(),
                         valueCppTypes.end(),
                         std::back_inserter(castValueCppTypes),
                         [](const auto& cppType) {
                             return cppType.has_value();
                         });
            const std::optional<std::string> commonCppType = commonArithmeticCppType(castValueCppTypes);
            if (!commonCppType || (!nullCastArms.empty() && widenedColumns[columnIndex].nullCastCppType !=
                                                                "std::optional<" + *commonCppType + ">")) {
                return false;
            }
            ResultColumnWidening& widening = widenedColumns[columnIndex];
            widening.asOptionalArms.clear();
            widening.commonCastArms.clear();
            widening.commonCastCppType = *commonCppType;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const SelectNode* arm = arms[armIndex];
                if (castsNull(armIndex)) {
                    continue;
                }
                // A row id is a `long long` where the other arms are cast to an `int64_t`, and an
                // integer literal past `int` a `long` or a `long long` by platform, so either is cast
                // as well, once: `cast<int64_t>(3000000000)` keeps its value on every platform.
                const bool castsArm = valueCppTypes[armIndex] != commonCppType ||
                                      armReadsDistinctInt64Type(*armColumns[armIndex].at(columnIndex).expression,
                                                                armResolvers[armIndex],
                                                                context);
                if (castsArm) {
                    widening.commonCastArms.push_back(arm);
                    std::erase(widening.integerCastArms, arm);
                }
                if (nullable && (castsArm || !optionalValueCppType(*columnArmCppTypes[columnIndex][armIndex]))) {
                    widening.asOptionalArms.push_back(arm);
                }
            }
            return true;
        };
        const auto castColumns = [&](const std::vector<size_t>& columnIndices) {
            widenedColumns = widenedAsWritten;
            return !columnIndices.empty() &&
                   std::all_of(columnIndices.begin(), columnIndices.end(), castToCommonType) && rowsReadBackWhole();
        };
        widenedColumns = widenedAsWritten;
        const auto rowsAsWritten = armRows();
        const auto commonRowAsWritten = rowsAsWritten ? commonRowCppType(*rowsAsWritten) : std::nullopt;
        std::vector<size_t> narrowedColumns;
        std::vector<size_t> differingColumns;
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            if (!columnArmsDiffer(columnIndex)) {
                continue;
            }
            differingColumns.push_back(columnIndex);
            const bool widened = std::any_of(mixedColumns.begin(), mixedColumns.end(), [&](const auto& mixedColumn) {
                return mixedColumn.first == columnIndex;
            });
            const bool narrowed =
                commonRowAsWritten && !columnReadsBackWhole(*rowsAsWritten, *commonRowAsWritten, columnIndex);
            if (widened || narrowed) {
                narrowedColumns.push_back(columnIndex);
            }
        }
        if (castColumns(narrowedColumns) || castColumns(differingColumns)) {
            return settledWidening();
        }
        // A NULL arm cast to `std::optional<T>` meets an arm of a value of its column as it is, but
        // the rows of the arms may still cross: `NULL, 1 UNION ALL 2, NULL` reads back
        // `std::tuple<std::optional<int>, int>` beside `std::tuple<int, std::optional<int>>`, and
        // neither converts to the other. Then the arms of a value of every such column move to
        // `std::optional` as well, and every arm reads the column back as an `std::optional`: the
        // rows meet at `std::tuple<std::optional<int>, std::optional<int>>`.
        // A `nullptr` converts to an `std::string` as it is, so a NULL arm beside text is left
        // `nullptr`, which crosses as well: `'a', NULL UNION ALL NULL, 'b'` reads back
        // `std::tuple<std::optional<std::string>, std::nullptr_t>` beside
        // `std::tuple<std::nullptr_t, std::optional<std::string>>`. Where the rows still do not meet,
        // such a NULL arm is cast to `std::optional<std::string>` like a NULL beside numbers, and the
        // rows meet at that.
        const auto widenBesideNullCasts = [&](bool castsNullArmsBesideText) {
            widenedColumns = widenedAsWritten;
            bool widens = false;
            for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
                ResultColumnWidening& widening = widenedColumns[columnIndex];
                const std::vector<std::optional<std::string>>& cppTypes = columnArmCppTypes[columnIndex];
                const auto readsNull = [](const auto& cppType) {
                    return cppType == kNullCppType;
                };
                const bool textBesideNull =
                    castsNullArmsBesideText && widening.nullCastArms.empty() &&
                    std::any_of(cppTypes.begin(), cppTypes.end(), readsNull) &&
                    !std::all_of(cppTypes.begin(), cppTypes.end(), readsNull) &&
                    std::all_of(cppTypes.begin(), cppTypes.end(), [](const auto& cppType) {
                        return cppType && (*cppType == kNullCppType ||
                                           optionalValueCppType(*cppType).value_or(*cppType) == "std::string");
                    });
                if (textBesideNull) {
                    widening.nullCastCppType = "std::optional<std::string>";
                    for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                        if (readsNull(cppTypes[armIndex])) {
                            widening.nullCastArms.push_back(arms[armIndex]);
                        }
                    }
                    widens = true;
                }
                if (widening.nullCastArms.empty()) {
                    continue;
                }
                for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                    const SelectNode* arm = arms[armIndex];
                    const auto listed = [arm](const std::vector<const SelectNode*>& listedArms) {
                        return std::find(listedArms.begin(), listedArms.end(), arm) != listedArms.end();
                    };
                    if (listed(widening.nullCastArms) || listed(widening.asOptionalArms) ||
                        optionalValueCppType(*cppTypes[armIndex])) {
                        continue;
                    }
                    widening.asOptionalArms.push_back(arm);
                    widens = true;
                }
            }
            return widens && rowsReadBackWhole();
        };
        if (widenBesideNullCasts(false) || widenBesideNullCasts(true)) {
            return settledWidening();
        }
        widenedColumns = widenedAsWritten;
        return settledWidening();
    }

}  // namespace sqlite2orm
