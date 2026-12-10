#include "codegen_utils.h"
#include "codegen_context.h"
#include "select_scope_columns.h"

#include <sqlite2orm/ast.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sqlite2orm {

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
        // A column reference is read back as the field it names, which the arm answers over its own
        // FROM: `u.x` over `FROM u` and over `FROM t LEFT JOIN u` is `U::x`, an `int64_t`, in both
        // arms, and only the second may answer NULL.
        const auto armResultCppType = [](const AstNode& expression,
                                         const ReferencedColumnResolver& resolveColumn) -> std::optional<std::string> {
            if (std::optional<std::string> cppType = generatedResultColumnCppType(expression, resolveColumn)) {
                return cppType;
            }
            const AstNode& generatedNode = generatedOperandNode(expression);
            if (dynamic_cast<const ColumnRefNode*>(&generatedNode) ||
                dynamic_cast<const QualifiedColumnRefNode*>(&generatedNode)) {
                if (const SourceTableColumn* column = resolveColumn(generatedNode)) {
                    return sourceColumnFieldCppType(*column);
                }
            }
            return std::nullopt;
        };
        std::vector<ResultColumnWidening> widenedColumns(columnCount);
        const SelectNode& leadingArm = *arms.front();
        for (size_t columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
            const AstNode& leadingExpression = *leadingArm.columns.at(columnIndex).expression;
            const std::optional<std::string> cppType = armResultCppType(leadingExpression, armResolvers.front());
            bool sameTypeEverywhere = true;
            bool everyArmNeedsIntegerCast = true;
            bool someArmNeedsWidening = false;
            for (size_t armIndex = 0; armIndex < arms.size(); ++armIndex) {
                const SelectNode& arm = *arms[armIndex];
                const ReferencedColumnResolver& resolveColumn = armResolvers[armIndex];
                const AstNode& columnExpression = *arm.columns.at(columnIndex).expression;
                // Where no type can be named here — a call sqlite_orm types as one of its arguments,
                // a column the scope does not resolve — an arm spelling the same expression over the
                // same sources is generated as the same code, and so comes out as the same type
                // whatever it is.
                const bool sameType =
                    cppType ? armResultCppType(columnExpression, resolveColumn) == cppType
                            : arm.fromClause == leadingArm.fromClause && columnExpression == leadingExpression;
                if (!sameType) {
                    sameTypeEverywhere = false;
                    break;
                }
                everyArmNeedsIntegerCast = everyArmNeedsIntegerCast && selectResultNeedsIntegerCast(columnExpression);
                someArmNeedsWidening =
                    someArmNeedsWidening ||
                    (cppType &&
                     resultNeedsAsOptional(columnExpression, context, resolveColumn, armNullExtensions[armIndex]));
            }
            if (!sameTypeEverywhere) {
                continue;
            }
            // Every arm is a bitwise operator here, so every arm comes out `int` and every arm is
            // cast: the arms move to `int64_t` together and keep their common type.
            widenedColumns[columnIndex].integerCast = everyArmNeedsIntegerCast;
            if (cppType) {
                // `upper(b) UNION ALL upper(c)` comes out `std::string` in both arms, and either
                // arm reads a NULL back as the empty string, so both arms move to
                // `std::optional<std::string>` together, whichever of them answers the NULL. So
                // does `u.y FROM u UNION u.y FROM t LEFT JOIN u`, the NULL of the second arm.
                widenedColumns[columnIndex].asOptional = someArmNeedsWidening;
            } else {
                // Whether a call sqlite_orm types as an argument needs the widening turns on the
                // type its argument columns are read back as — `coalesce(b, c)` over INTEGER
                // columns carries the optional of the field and does not — which the arm answers
                // over its own FROM as a plain SELECT would. Every arm here is the same expression
                // over the same FROM, so every arm answers alike.
                widenedColumns[columnIndex].asOptionalAsPlainSelect = true;
            }
        }
        return widenedColumns;
    }

}  // namespace sqlite2orm
