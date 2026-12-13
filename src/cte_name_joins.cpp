#include "cte_name_joins.h"

#include "codegen_utils.h"

#include <initializer_list>
#include <string>
#include <vector>

namespace sqlite2orm {

    namespace {

        /** The walk behind `statementJoinsCteByColumnNames`, over every node that can hold a subquery. */
        class CteNameJoinFinder {
          public:
            explicit CteNameJoinFinder(std::string_view cteName) : cteKey(normalizeSqlIdentifier(cteName)) {}

            bool inStatement(const AstNode* node) const {
                if (!node) {
                    return false;
                }
                if (const auto* select = dynamic_cast<const SelectNode*>(node)) {
                    return this->joinsByNames(select->fromClause) || this->inClauses(*select);
                }
                if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(node)) {
                    for (const auto& arm: compound->selects) {
                        if (this->inStatement(arm.get())) {
                            return true;
                        }
                    }
                    return false;
                }
                if (const auto* with = dynamic_cast<const WithQueryNode*>(node)) {
                    for (const auto& cte: with->clause.tables) {
                        if (this->inStatement(cte.query.get())) {
                            return true;
                        }
                    }
                    return this->inStatement(with->statement.get());
                }
                if (const auto* insert = dynamic_cast<const InsertNode*>(node)) {
                    return this->inInsert(*insert);
                }
                if (const auto* update = dynamic_cast<const UpdateNode*>(node)) {
                    return this->joinsByNames(update->fromClause) || this->inFrom(update->fromClause) ||
                           this->inAssignments(update->assignments) || this->inExpression(update->whereClause.get()) ||
                           this->inReturning(update->returning);
                }
                if (const auto* deleteNode = dynamic_cast<const DeleteNode*>(node)) {
                    return this->inExpression(deleteNode->whereClause.get()) ||
                           this->inReturning(deleteNode->returning);
                }
                return false;
            }

          private:
            std::string cteKey;

            /** Whether the FROM `items` read the CTE beside a join matching columns by name. */
            bool joinsByNames(const std::vector<FromClauseItem>& items) const {
                bool readsCte = false;
                bool matchesNames = false;
                for (const auto& item: items) {
                    readsCte = readsCte || (!item.table.derivedSelect &&
                                            normalizeSqlIdentifier(item.table.tableName) == this->cteKey);
                    matchesNames = matchesNames || !item.usingColumnNames.empty() ||
                                   item.leadingJoin == JoinKind::naturalInnerJoin ||
                                   item.leadingJoin == JoinKind::naturalLeftJoin;
                }
                return readsCte && matchesNames;
            }

            bool inClauses(const SelectNode& select) const {
                for (const auto& column: select.columns) {
                    if (this->inExpression(column.expression.get())) {
                        return true;
                    }
                }
                if (this->inFrom(select.fromClause)) {
                    return true;
                }
                if (this->inAny({select.whereClause.get(),
                                 select.having.get(),
                                 select.limitValue.get(),
                                 select.offsetValue.get()}) ||
                    this->inOrderBy(select.orderBy)) {
                    return true;
                }
                if (select.groupBy) {
                    for (const auto& expression: select.groupBy->expressions) {
                        if (this->inExpression(expression.get())) {
                            return true;
                        }
                    }
                }
                for (const auto& window: select.namedWindows) {
                    if (this->inOver(window.definition.get())) {
                        return true;
                    }
                }
                return false;
            }

            bool inFrom(const std::vector<FromClauseItem>& items) const {
                for (const auto& item: items) {
                    if (this->inExpression(item.onExpression.get()) ||
                        this->inStatement(item.table.derivedSelect.get())) {
                        return true;
                    }
                    for (const auto& argument: item.table.tableFunctionArgs) {
                        if (this->inExpression(argument.get())) {
                            return true;
                        }
                    }
                }
                return false;
            }

            bool inInsert(const InsertNode& insert) const {
                for (const auto& row: insert.valueRows) {
                    for (const auto& value: row) {
                        if (this->inExpression(value.get())) {
                            return true;
                        }
                    }
                }
                return this->inStatement(insert.selectStatement.get()) ||
                       this->inAny({insert.upsertConflictWhere.get(), insert.upsertUpdateWhere.get()}) ||
                       this->inAssignments(insert.upsertUpdateAssignments) || this->inReturning(insert.returning);
            }

            bool inAssignments(const std::vector<UpdateAssignment>& assignments) const {
                for (const auto& assignment: assignments) {
                    if (this->inExpression(assignment.value.get())) {
                        return true;
                    }
                }
                return false;
            }

            bool inReturning(const std::vector<ReturningColumn>& returning) const {
                for (const auto& column: returning) {
                    if (this->inExpression(column.expression.get())) {
                        return true;
                    }
                }
                return false;
            }

            bool inOrderBy(const std::vector<OrderByTerm>& terms) const {
                for (const auto& term: terms) {
                    if (this->inExpression(term.expression.get())) {
                        return true;
                    }
                }
                return false;
            }

            bool inOver(const OverClause* over) const {
                if (!over) {
                    return false;
                }
                for (const auto& expression: over->partitionBy) {
                    if (this->inExpression(expression.get())) {
                        return true;
                    }
                }
                return this->inOrderBy(over->orderBy) ||
                       (over->frame && this->inAny({over->frame->start.expr.get(), over->frame->end.expr.get()}));
            }

            bool inAny(std::initializer_list<const AstNode*> nodes) const {
                for (const AstNode* node: nodes) {
                    if (this->inExpression(node)) {
                        return true;
                    }
                }
                return false;
            }

            bool inExpression(const AstNode* node) const {
                if (!node) {
                    return false;
                }
                if (const auto* subquery = dynamic_cast<const SubqueryNode*>(node)) {
                    return this->inStatement(subquery->select.get());
                }
                if (const auto* exists = dynamic_cast<const ExistsNode*>(node)) {
                    return this->inStatement(exists->select.get());
                }
                if (const auto* in = dynamic_cast<const InNode*>(node)) {
                    for (const auto& value: in->values) {
                        if (this->inExpression(value.get())) {
                            return true;
                        }
                    }
                    return this->inExpression(in->operand.get()) || this->inStatement(in->subquerySelect.get());
                }
                if (const auto* unary = dynamic_cast<const UnaryOperatorNode*>(node)) {
                    return this->inExpression(unary->operand.get());
                }
                if (const auto* binary = dynamic_cast<const BinaryOperatorNode*>(node)) {
                    return this->inAny({binary->lhs.get(), binary->rhs.get()});
                }
                if (const auto* isNull = dynamic_cast<const IsNullNode*>(node)) {
                    return this->inExpression(isNull->operand.get());
                }
                if (const auto* isNotNull = dynamic_cast<const IsNotNullNode*>(node)) {
                    return this->inExpression(isNotNull->operand.get());
                }
                if (const auto* between = dynamic_cast<const BetweenNode*>(node)) {
                    return this->inAny({between->operand.get(), between->low.get(), between->high.get()});
                }
                if (const auto* like = dynamic_cast<const LikeNode*>(node)) {
                    return this->inAny({like->operand.get(), like->pattern.get(), like->escape.get()});
                }
                if (const auto* glob = dynamic_cast<const GlobNode*>(node)) {
                    return this->inAny({glob->operand.get(), glob->pattern.get()});
                }
                if (const auto* regexp = dynamic_cast<const RegexpNode*>(node)) {
                    return this->inAny({regexp->operand.get(), regexp->pattern.get()});
                }
                if (const auto* match = dynamic_cast<const MatchNode*>(node)) {
                    return this->inAny({match->operand.get(), match->pattern.get()});
                }
                if (const auto* call = dynamic_cast<const FunctionCallNode*>(node)) {
                    for (const auto& argument: call->arguments) {
                        if (this->inExpression(argument.get())) {
                            return true;
                        }
                    }
                    return this->inExpression(call->filterWhere.get()) || this->inOver(call->over.get());
                }
                if (const auto* cast = dynamic_cast<const CastNode*>(node)) {
                    return this->inExpression(cast->operand.get());
                }
                if (const auto* caseNode = dynamic_cast<const CaseNode*>(node)) {
                    for (const auto& branch: caseNode->branches) {
                        if (this->inAny({branch.condition.get(), branch.result.get()})) {
                            return true;
                        }
                    }
                    return this->inAny({caseNode->operand.get(), caseNode->elseResult.get()});
                }
                if (const auto* collate = dynamic_cast<const CollateNode*>(node)) {
                    return this->inExpression(collate->operand.get());
                }
                if (const auto* raise = dynamic_cast<const RaiseNode*>(node)) {
                    return this->inExpression(raise->message.get());
                }
                return false;
            }
        };

    }  // namespace

    bool statementJoinsCteByColumnNames(const AstNode* statement, std::string_view cteName) {
        return CteNameJoinFinder{cteName}.inStatement(statement);
    }

}  // namespace sqlite2orm
