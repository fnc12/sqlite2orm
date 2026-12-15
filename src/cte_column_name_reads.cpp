#include "cte_column_name_reads.h"

#include "codegen_utils.h"

#include <initializer_list>
#include <optional>

namespace sqlite2orm {

    namespace {

        /** The walk behind `statementReadsCteColumnByName`, over every node that can hold a column reference. */
        class CteColumnNameReadFinder {
          public:
            /** The qualifiers in scope that name the CTE: its name or its aliases. */
            using Scope = std::set<std::string>;

            CteColumnNameReadFinder(std::string_view cteName, const std::set<std::string>& columnKeys) :
                cteKey(normalizeSqlIdentifier(cteName)), columnKeys(columnKeys) {}

            bool inStatement(const AstNode* node, const Scope& outer) const {
                if (!node) {
                    return false;
                }
                if (const auto* select = dynamic_cast<const SelectNode*>(node)) {
                    return this->inClauses(*select, outer, this->scopePastFrom(select->fromClause, outer));
                }
                if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(node)) {
                    for (const auto& arm: compound->selects) {
                        if (this->inStatement(arm.get(), outer)) {
                            return true;
                        }
                    }
                    return false;
                }
                if (const auto* with = dynamic_cast<const WithQueryNode*>(node)) {
                    for (const auto& cte: with->clause.tables) {
                        if (this->inStatement(cte.query.get(), outer)) {
                            return true;
                        }
                    }
                    return this->inStatement(with->statement.get(), outer);
                }
                if (const auto* insert = dynamic_cast<const InsertNode*>(node)) {
                    return this->inInsert(*insert, outer);
                }
                if (const auto* update = dynamic_cast<const UpdateNode*>(node)) {
                    const Scope scope =
                        this->scopePastFrom(update->fromClause, withoutTable(outer, update->tableName, update->alias));
                    return this->inFrom(update->fromClause, outer, scope) ||
                           this->inAssignments(update->assignments, scope) ||
                           this->inExpression(update->whereClause.get(), scope) ||
                           this->inReturning(update->returning, scope);
                }
                if (const auto* deleteNode = dynamic_cast<const DeleteNode*>(node)) {
                    const Scope scope = withoutTable(outer, deleteNode->tableName, deleteNode->alias);
                    return this->inExpression(deleteNode->whereClause.get(), scope) ||
                           this->inReturning(deleteNode->returning, scope);
                }
                return false;
            }

          private:
            std::string cteKey;
            const std::set<std::string>& columnKeys;

            /** `outer` without the qualifier a table of a DML statement takes, which hides a CTE of that name. */
            static Scope
            withoutTable(const Scope& outer, const std::string& tableName, const std::optional<std::string>& alias) {
                Scope scope = outer;
                scope.erase(normalizeSqlIdentifier(alias ? *alias : tableName));
                return scope;
            }

            /** The qualifiers naming the CTE past the FROM `items`, over `outer`. */
            Scope scopePastFrom(const std::vector<FromClauseItem>& items, const Scope& outer) const {
                Scope scope = outer;
                for (const auto& item: items) {
                    if (item.table.derivedSelect) {
                        if (item.table.alias) {
                            scope.erase(normalizeSqlIdentifier(*item.table.alias));
                        }
                        continue;
                    }
                    const std::string qualifier =
                        normalizeSqlIdentifier(item.table.alias ? *item.table.alias : item.table.tableName);
                    if (normalizeSqlIdentifier(item.table.tableName) == this->cteKey) {
                        scope.insert(qualifier);
                    } else {
                        scope.erase(qualifier);
                    }
                }
                return scope;
            }

            /** Whether the FROM `items` read the column: `scope` past them, `outer` above them. */
            bool inFrom(const std::vector<FromClauseItem>& items, const Scope& outer, const Scope& scope) const {
                for (const auto& item: items) {
                    if (this->inExpression(item.onExpression.get(), scope) ||
                        this->inStatement(item.table.derivedSelect.get(), outer)) {
                        return true;
                    }
                    for (const auto& argument: item.table.tableFunctionArgs) {
                        if (this->inExpression(argument.get(), scope)) {
                            return true;
                        }
                    }
                }
                return false;
            }

            /** Whether `insert` reads the column: its SELECT over `outer`, its other clauses past its table. */
            bool inInsert(const InsertNode& insert, const Scope& outer) const {
                const Scope scope = withoutTable(outer, insert.tableName, std::nullopt);
                for (const auto& row: insert.valueRows) {
                    for (const auto& value: row) {
                        if (this->inExpression(value.get(), scope)) {
                            return true;
                        }
                    }
                }
                return this->inStatement(insert.selectStatement.get(), outer) ||
                       this->inAny({insert.upsertConflictWhere.get(), insert.upsertUpdateWhere.get()}, scope) ||
                       this->inAssignments(insert.upsertUpdateAssignments, scope) ||
                       this->inReturning(insert.returning, scope);
            }

            bool inAssignments(const std::vector<UpdateAssignment>& assignments, const Scope& scope) const {
                for (const auto& assignment: assignments) {
                    if (this->inExpression(assignment.value.get(), scope)) {
                        return true;
                    }
                }
                return false;
            }

            bool inReturning(const std::vector<ReturningColumn>& returning, const Scope& scope) const {
                for (const auto& column: returning) {
                    if (this->inExpression(column.expression.get(), scope)) {
                        return true;
                    }
                }
                return false;
            }

            /** Whether the clauses of `select` read the column: `scope` past its FROM, `outer` above it. */
            bool inClauses(const SelectNode& select, const Scope& outer, const Scope& scope) const {
                for (const auto& column: select.columns) {
                    if (this->inExpression(column.expression.get(), scope)) {
                        return true;
                    }
                }
                if (this->inFrom(select.fromClause, outer, scope) ||
                    this->inExpression(select.whereClause.get(), scope) ||
                    this->inExpression(select.having.get(), scope) ||
                    this->inExpression(select.limitValue.get(), scope) ||
                    this->inExpression(select.offsetValue.get(), scope) || this->inOrderBy(select.orderBy, scope)) {
                    return true;
                }
                if (select.groupBy) {
                    for (const auto& expression: select.groupBy->expressions) {
                        if (this->inExpression(expression.get(), scope)) {
                            return true;
                        }
                    }
                }
                for (const auto& window: select.namedWindows) {
                    if (this->inOver(window.definition.get(), scope)) {
                        return true;
                    }
                }
                return false;
            }

            bool inOrderBy(const std::vector<OrderByTerm>& terms, const Scope& scope) const {
                for (const auto& term: terms) {
                    if (this->inExpression(term.expression.get(), scope)) {
                        return true;
                    }
                }
                return false;
            }

            bool inOver(const OverClause* over, const Scope& scope) const {
                if (!over) {
                    return false;
                }
                for (const auto& expression: over->partitionBy) {
                    if (this->inExpression(expression.get(), scope)) {
                        return true;
                    }
                }
                return this->inOrderBy(over->orderBy, scope) ||
                       (over->frame && (this->inExpression(over->frame->start.expr.get(), scope) ||
                                        this->inExpression(over->frame->end.expr.get(), scope)));
            }

            bool inAny(std::initializer_list<const AstNode*> nodes, const Scope& scope) const {
                for (const AstNode* node: nodes) {
                    if (this->inExpression(node, scope)) {
                        return true;
                    }
                }
                return false;
            }

            bool inExpression(const AstNode* node, const Scope& scope) const {
                if (!node) {
                    return false;
                }
                if (const auto* reference = dynamic_cast<const ColumnRefNode*>(node)) {
                    return !scope.empty() && this->columnKeys.contains(normalizeSqlIdentifier(reference->columnName));
                }
                if (const auto* reference = dynamic_cast<const QualifiedColumnRefNode*>(node)) {
                    return !reference->schemaName && scope.contains(normalizeSqlIdentifier(reference->tableName)) &&
                           this->columnKeys.contains(normalizeSqlIdentifier(reference->columnName));
                }
                if (const auto* subquery = dynamic_cast<const SubqueryNode*>(node)) {
                    return this->inStatement(subquery->select.get(), scope);
                }
                if (const auto* exists = dynamic_cast<const ExistsNode*>(node)) {
                    return this->inStatement(exists->select.get(), scope);
                }
                if (const auto* in = dynamic_cast<const InNode*>(node)) {
                    for (const auto& value: in->values) {
                        if (this->inExpression(value.get(), scope)) {
                            return true;
                        }
                    }
                    return this->inExpression(in->operand.get(), scope) ||
                           this->inStatement(in->subquerySelect.get(), scope);
                }
                if (const auto* unary = dynamic_cast<const UnaryOperatorNode*>(node)) {
                    return this->inExpression(unary->operand.get(), scope);
                }
                if (const auto* binary = dynamic_cast<const BinaryOperatorNode*>(node)) {
                    return this->inAny({binary->lhs.get(), binary->rhs.get()}, scope);
                }
                if (const auto* isNull = dynamic_cast<const IsNullNode*>(node)) {
                    return this->inExpression(isNull->operand.get(), scope);
                }
                if (const auto* isNotNull = dynamic_cast<const IsNotNullNode*>(node)) {
                    return this->inExpression(isNotNull->operand.get(), scope);
                }
                if (const auto* between = dynamic_cast<const BetweenNode*>(node)) {
                    return this->inAny({between->operand.get(), between->low.get(), between->high.get()}, scope);
                }
                if (const auto* like = dynamic_cast<const LikeNode*>(node)) {
                    return this->inAny({like->operand.get(), like->pattern.get(), like->escape.get()}, scope);
                }
                if (const auto* glob = dynamic_cast<const GlobNode*>(node)) {
                    return this->inAny({glob->operand.get(), glob->pattern.get()}, scope);
                }
                if (const auto* regexp = dynamic_cast<const RegexpNode*>(node)) {
                    return this->inAny({regexp->operand.get(), regexp->pattern.get()}, scope);
                }
                if (const auto* match = dynamic_cast<const MatchNode*>(node)) {
                    return this->inAny({match->operand.get(), match->pattern.get()}, scope);
                }
                if (const auto* call = dynamic_cast<const FunctionCallNode*>(node)) {
                    for (const auto& argument: call->arguments) {
                        if (this->inExpression(argument.get(), scope)) {
                            return true;
                        }
                    }
                    return this->inExpression(call->filterWhere.get(), scope) || this->inOver(call->over.get(), scope);
                }
                if (const auto* cast = dynamic_cast<const CastNode*>(node)) {
                    return this->inExpression(cast->operand.get(), scope);
                }
                if (const auto* caseNode = dynamic_cast<const CaseNode*>(node)) {
                    for (const auto& branch: caseNode->branches) {
                        if (this->inAny({branch.condition.get(), branch.result.get()}, scope)) {
                            return true;
                        }
                    }
                    return this->inAny({caseNode->operand.get(), caseNode->elseResult.get()}, scope);
                }
                if (const auto* collate = dynamic_cast<const CollateNode*>(node)) {
                    return this->inExpression(collate->operand.get(), scope);
                }
                if (const auto* raise = dynamic_cast<const RaiseNode*>(node)) {
                    return this->inExpression(raise->message.get(), scope);
                }
                return false;
            }
        };

    }  // namespace

    bool statementReadsCteColumnByName(const AstNode* statement,
                                       std::string_view cteName,
                                       const std::set<std::string>& columnKeys) {
        return CteColumnNameReadFinder{cteName, columnKeys}.inStatement(statement, {});
    }

}  // namespace sqlite2orm
