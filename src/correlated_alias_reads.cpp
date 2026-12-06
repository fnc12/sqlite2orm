#include "correlated_alias_reads.h"

#include "codegen_utils.h"

#include <string>

namespace sqlite2orm {

    namespace {

        /** The walk behind `subqueryReadsAliasPastPlainTable`, over every node that can hold a subquery. */
        class CorrelatedAliasReadFinder {
          public:
            CorrelatedAliasReadFinder(std::string_view alias, std::string_view tableName) :
                aliasKey(normalizeSqlIdentifier(alias)), tableKey(normalizeSqlIdentifier(tableName)) {}

            /** Whether the clauses of `select` read the alias past a plain table, `shadowed` already where one
             *  is above. */
            bool inClauses(const SelectNode& select, bool shadowed) const {
                for (const auto& column: select.columns) {
                    if (this->inExpression(column.expression.get(), shadowed)) {
                        return true;
                    }
                }
                for (const auto& item: select.fromClause) {
                    if (this->inExpression(item.onExpression.get(), shadowed) ||
                        this->inStatement(item.table.derivedSelect.get(), shadowed)) {
                        return true;
                    }
                    for (const auto& argument: item.table.tableFunctionArgs) {
                        if (this->inExpression(argument.get(), shadowed)) {
                            return true;
                        }
                    }
                }
                if (this->inExpression(select.whereClause.get(), shadowed) ||
                    this->inExpression(select.having.get(), shadowed) ||
                    this->inExpression(select.limitValue.get(), shadowed) ||
                    this->inExpression(select.offsetValue.get(), shadowed) ||
                    this->inOrderBy(select.orderBy, shadowed)) {
                    return true;
                }
                if (select.groupBy) {
                    for (const auto& expression: select.groupBy->expressions) {
                        if (this->inExpression(expression.get(), shadowed)) {
                            return true;
                        }
                    }
                }
                for (const auto& window: select.namedWindows) {
                    if (this->inOver(window.definition.get(), shadowed)) {
                        return true;
                    }
                }
                return false;
            }

          private:
            std::string aliasKey;
            std::string tableKey;

            bool namesAlias(const FromTableClause& table) const {
                return normalizeSqlIdentifier(table.alias ? *table.alias : table.tableName) == this->aliasKey;
            }

            bool readsTablePlain(const FromClauseItem& item, bool leadsBareStar) const {
                const bool natural =
                    item.leadingJoin == JoinKind::naturalInnerJoin || item.leadingJoin == JoinKind::naturalLeftJoin;
                return !item.table.derivedSelect && normalizeSqlIdentifier(item.table.tableName) == this->tableKey &&
                       (!item.table.alias || leadsBareStar || natural);
            }

            bool inStatement(const AstNode* node, bool shadowed) const {
                if (!node) {
                    return false;
                }
                if (const auto* select = dynamic_cast<const SelectNode*>(node)) {
                    const bool bareStar = select->columns.size() == 1u && !select->columns.front().expression;
                    for (size_t index = 0; index < select->fromClause.size(); ++index) {
                        const auto& item = select->fromClause.at(index);
                        if (!item.table.derivedSelect && this->namesAlias(item.table)) {
                            return false;
                        }
                        shadowed = shadowed || this->readsTablePlain(item, bareStar && index == 0u);
                    }
                    return this->inClauses(*select, shadowed);
                }
                if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(node)) {
                    for (const auto& arm: compound->selects) {
                        if (this->inStatement(arm.get(), shadowed)) {
                            return true;
                        }
                    }
                    return false;
                }
                if (const auto* with = dynamic_cast<const WithQueryNode*>(node)) {
                    for (const auto& cte: with->clause.tables) {
                        if (this->inStatement(cte.query.get(), shadowed)) {
                            return true;
                        }
                    }
                    return this->inStatement(with->statement.get(), shadowed);
                }
                return false;
            }

            bool inOrderBy(const std::vector<OrderByTerm>& terms, bool shadowed) const {
                for (const auto& term: terms) {
                    if (this->inExpression(term.expression.get(), shadowed)) {
                        return true;
                    }
                }
                return false;
            }

            bool inOver(const OverClause* over, bool shadowed) const {
                if (!over) {
                    return false;
                }
                for (const auto& expression: over->partitionBy) {
                    if (this->inExpression(expression.get(), shadowed)) {
                        return true;
                    }
                }
                return this->inOrderBy(over->orderBy, shadowed) ||
                       (over->frame && (this->inExpression(over->frame->start.expr.get(), shadowed) ||
                                        this->inExpression(over->frame->end.expr.get(), shadowed)));
            }

            bool inAny(std::initializer_list<const AstNode*> nodes, bool shadowed) const {
                for (const AstNode* node: nodes) {
                    if (this->inExpression(node, shadowed)) {
                        return true;
                    }
                }
                return false;
            }

            bool inExpression(const AstNode* node, bool shadowed) const {
                if (!node) {
                    return false;
                }
                if (const auto* reference = dynamic_cast<const QualifiedColumnRefNode*>(node)) {
                    return shadowed && !reference->schemaName &&
                           normalizeSqlIdentifier(reference->tableName) == this->aliasKey;
                }
                if (const auto* subquery = dynamic_cast<const SubqueryNode*>(node)) {
                    return this->inStatement(subquery->select.get(), shadowed);
                }
                if (const auto* exists = dynamic_cast<const ExistsNode*>(node)) {
                    return this->inStatement(exists->select.get(), shadowed);
                }
                if (const auto* in = dynamic_cast<const InNode*>(node)) {
                    for (const auto& value: in->values) {
                        if (this->inExpression(value.get(), shadowed)) {
                            return true;
                        }
                    }
                    return this->inExpression(in->operand.get(), shadowed) ||
                           this->inStatement(in->subquerySelect.get(), shadowed);
                }
                if (const auto* unary = dynamic_cast<const UnaryOperatorNode*>(node)) {
                    return this->inExpression(unary->operand.get(), shadowed);
                }
                if (const auto* binary = dynamic_cast<const BinaryOperatorNode*>(node)) {
                    return this->inAny({binary->lhs.get(), binary->rhs.get()}, shadowed);
                }
                if (const auto* isNull = dynamic_cast<const IsNullNode*>(node)) {
                    return this->inExpression(isNull->operand.get(), shadowed);
                }
                if (const auto* isNotNull = dynamic_cast<const IsNotNullNode*>(node)) {
                    return this->inExpression(isNotNull->operand.get(), shadowed);
                }
                if (const auto* between = dynamic_cast<const BetweenNode*>(node)) {
                    return this->inAny({between->operand.get(), between->low.get(), between->high.get()}, shadowed);
                }
                if (const auto* like = dynamic_cast<const LikeNode*>(node)) {
                    return this->inAny({like->operand.get(), like->pattern.get(), like->escape.get()}, shadowed);
                }
                if (const auto* glob = dynamic_cast<const GlobNode*>(node)) {
                    return this->inAny({glob->operand.get(), glob->pattern.get()}, shadowed);
                }
                if (const auto* regexp = dynamic_cast<const RegexpNode*>(node)) {
                    return this->inAny({regexp->operand.get(), regexp->pattern.get()}, shadowed);
                }
                if (const auto* match = dynamic_cast<const MatchNode*>(node)) {
                    return this->inAny({match->operand.get(), match->pattern.get()}, shadowed);
                }
                if (const auto* call = dynamic_cast<const FunctionCallNode*>(node)) {
                    for (const auto& argument: call->arguments) {
                        if (this->inExpression(argument.get(), shadowed)) {
                            return true;
                        }
                    }
                    return this->inExpression(call->filterWhere.get(), shadowed) ||
                           this->inOver(call->over.get(), shadowed);
                }
                if (const auto* cast = dynamic_cast<const CastNode*>(node)) {
                    return this->inExpression(cast->operand.get(), shadowed);
                }
                if (const auto* caseNode = dynamic_cast<const CaseNode*>(node)) {
                    for (const auto& branch: caseNode->branches) {
                        if (this->inAny({branch.condition.get(), branch.result.get()}, shadowed)) {
                            return true;
                        }
                    }
                    return this->inAny({caseNode->operand.get(), caseNode->elseResult.get()}, shadowed);
                }
                if (const auto* collate = dynamic_cast<const CollateNode*>(node)) {
                    return this->inExpression(collate->operand.get(), shadowed);
                }
                if (const auto* raise = dynamic_cast<const RaiseNode*>(node)) {
                    return this->inExpression(raise->message.get(), shadowed);
                }
                return false;
            }
        };

    }  // namespace

    bool
    subqueryReadsAliasPastPlainTable(const SelectNode& select, std::string_view alias, std::string_view tableName) {
        return CorrelatedAliasReadFinder{alias, tableName}.inClauses(select, false);
    }

}  // namespace sqlite2orm
