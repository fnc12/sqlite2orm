#include "codegen_with.h"
#include "codegen_compound_widening.h"
#include "codegen_context.h"
#include "codegen_select_from.h"
#include "codegen_utils.h"
#include "cte_column_name_reads.h"
#include "cte_name_joins.h"
#include "select_scope_columns.h"
#include <sqlite2orm/codegen.h>
#include <sqlite2orm/utils.h>

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace sqlite2orm {

    namespace {

        /**
         *  Renames each repeated name of `names` the way SQLite names the columns of a result: the
         *  second `id` is `id:1`, the third `id:2`, a name already ending in `:N` counted from the
         *  name before it, until the name is one no column before it has (sqlite3ColumnsFromExprList).
         *  The names it gives.
         */
        std::set<std::string> renameRepeatedColumnNames(std::vector<std::string>& names) {
            std::set<std::string> renamedNames;
            std::set<std::string> takenNames;
            for (std::string& name: names) {
                unsigned count = 0;
                while (takenNames.contains(name)) {
                    size_t baseLength = name.size();
                    while (baseLength > 0 && name[baseLength - 1] >= '0' && name[baseLength - 1] <= '9') {
                        --baseLength;
                    }
                    if (baseLength == 0 || name[baseLength - 1] != ':') {
                        baseLength = name.size();
                    } else {
                        --baseLength;
                    }
                    name = name.substr(0, baseLength) + ":" + std::to_string(++count);
                }
                if (count > 0) {
                    renamedNames.insert(name);
                }
                takenNames.insert(name);
            }
            return renamedNames;
        }

        /**
         *  The column list a CTE is generated with: the list it is written with, or else the names
         *  of the result columns of its driving SELECT when one of them is an expression named by
         *  `AS`. Such a column is read through no member, so sqlite_orm can refer to it only by an
         *  alias the CTE declares: `WITH c AS (SELECT upper(name) AS nm, id AS k FROM users)` is
         *  generated as `WITH c(nm, k) AS (SELECT upper(name), id FROM users)` is. Empty when the
         *  CTE has no list and needs none, or when a result column has no name to take - a bare `*`,
         *  a `t.*` of a source whose columns the batch does not declare, or an expression with no
         *  alias. A `t.*` stands for the names of the columns it reads, so `SELECT t.*, NULL AS v
         *  FROM t` is listed `id, a, b, v`: with no list `v` had no name to read it by, and
         *  `column<cte_0>(&T::v)` did not compile (card 770). `namesEveryColumn` asks for the names
         *  even when no column is an expression: two columns read through one member need them as well.
         */
        struct CteColumnList {
            std::vector<std::string> names;
            std::vector<SourceSpan> spans;
            // The names of `names` given in place of a name a column before repeats (`id:1`).
            std::set<std::string> renamedNames;
        };

        /**
         *  Renames each name of `list` a column before it already has, as SQLite names the columns of
         *  a CTE whether or not the SQL wrote the list (`renameRepeatedColumnNames`, case aside),
         *  keeping its spelling up to its `:N`: `d(p, P)` names `p` and `P:1`, and `SELECT t.id,
         *  u.x + 1 AS id` names `id` and `id:1`. A list repeating a name declared one column alias
         *  twice and did not compile (card 752).
         */
        void renameRepeatedListNames(CteColumnList& list) {
            std::vector<std::string> names;
            for (const auto& columnName: list.names) {
                names.push_back(normalizeSqlIdentifier(columnName));
            }
            const std::vector<std::string> spelledNames = names;
            renameRepeatedColumnNames(names);
            for (size_t columnIndex = 0; columnIndex < names.size(); ++columnIndex) {
                if (names[columnIndex] != spelledNames[columnIndex]) {
                    const size_t suffixStart = names[columnIndex].rfind(':');
                    list.names[columnIndex] = "\"" +
                                              stripIdentifierQuotes(list.names[columnIndex]).substr(0, suffixStart) +
                                              names[columnIndex].substr(suffixStart) + "\"";
                    list.renamedNames.insert(list.names[columnIndex]);
                }
            }
        }

        std::optional<std::vector<std::string>> starColumnNames(const CodeGeneratorContext& context,
                                                                const SelectNode& select,
                                                                const QualifiedAsteriskNode* qualifier);

        CteColumnList cteColumnList(const CodeGeneratorContext& context,
                                    const WithClause& withClause,
                                    const CommonTableExpression& cte,
                                    bool namesEveryColumn = false) {
            if (!cte.columnNames.empty()) {
                CteColumnList list{cte.columnNames, cte.columnNameSpans};
                renameRepeatedListNames(list);
                return list;
            }
            const SelectNode* anchorSelect = dynamic_cast<const SelectNode*>(cte.query.get());
            if (auto* compound = dynamic_cast<const CompoundSelectNode*>(cte.query.get())) {
                if (!compound->selects.empty()) {
                    anchorSelect = dynamic_cast<const SelectNode*>(compound->selects[0].get());
                }
            }
            if (!anchorSelect) {
                return {};
            }
            CteColumnList list;
            bool namesAliasedExpression = false;
            bool readsStar = false;
            for (const auto& column: anchorSelect->columns) {
                const AstNode* expression = column.expression.get();
                const auto* columnRef = dynamic_cast<const ColumnRefNode*>(expression);
                const auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(expression);
                if (!column.alias.empty()) {
                    namesAliasedExpression = namesAliasedExpression || (!columnRef && !qualifiedRef);
                    list.names.push_back(column.alias);
                    list.spans.push_back(column.aliasSpan);
                } else if (columnRef) {
                    list.names.push_back(columnRef->columnName);
                    list.spans.push_back(SourceSpan{});
                } else if (qualifiedRef) {
                    list.names.push_back(qualifiedRef->columnName);
                    list.spans.push_back(SourceSpan{});
                } else if (const auto* star = dynamic_cast<const QualifiedAsteriskNode*>(expression)) {
                    // A CTE of this WITH the context does not read as one yet would be taken for the
                    // table its name shadows.
                    const std::string starKey = normalizeSqlIdentifier(star->tableName);
                    for (const FromClauseItem& item: anchorSelect->fromClause) {
                        const FromTableClause& source = item.table;
                        const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
                        const bool namedByStar =
                            normalizeSqlIdentifier(source.alias ? *source.alias : source.tableName) == starKey;
                        const bool unreadCte =
                            !context.activeCteTypedefByTableKey.contains(sourceKey) &&
                            std::any_of(withClause.tables.begin(),
                                        withClause.tables.end(),
                                        [&](const CommonTableExpression& withCte) {
                                            return normalizeSqlIdentifier(withCte.cteName) == sourceKey;
                                        });
                        if (namedByStar && unreadCte) {
                            return {};
                        }
                    }
                    const auto starNames =
                        star->schemaName ? std::nullopt : starColumnNames(context, *anchorSelect, star);
                    if (!starNames) {
                        return {};
                    }
                    list.names.insert(list.names.end(), starNames->begin(), starNames->end());
                    list.spans.insert(list.spans.end(), starNames->size(), SourceSpan{});
                    readsStar = true;
                } else if (expression && !expression->sourceSpan.text.empty()) {
                    // SQLite names an expression with no alias by its text as written, which the
                    // quotes keep whole: a list name is read through `stripIdentifierQuotes`.
                    list.names.push_back("\"" + expression->sourceSpan.text + "\"");
                    list.spans.push_back(SourceSpan{});
                } else {
                    return {};
                }
            }
            if (readsStar) {
                // No SQL wrote a list a star is listed in, so a name the star repeats is one SQLite
                // renames (`id:1`): such a CTE is left with no list, as it was before card 770.
                std::set<std::string> distinctNames;
                for (const auto& columnName: list.names) {
                    if (!distinctNames.insert(normalizeSqlIdentifier(columnName)).second) {
                        return {};
                    }
                }
            }
            if (!namesAliasedExpression && !namesEveryColumn) {
                return {};
            }
            renameRepeatedListNames(list);
            return list;
        }

        /**
         *  The normalized names of the columns a `*` of a CTE's driving SELECT stands for, or a `t.*`
         *  when `qualifier` is set: every column of each source the star reads, in order. Such a
         *  source is a table the batch declares, or an earlier CTE the batch names every column of.
         *  Nothing when the star reads a source whose columns the batch does not say — a view, a
         *  subquery, a table-valued function, a table it does not declare.
         */
        std::optional<std::vector<std::string>> starColumnNames(const CodeGeneratorContext& context,
                                                                const SelectNode& select,
                                                                const QualifiedAsteriskNode* qualifier) {
            std::vector<std::string> names;
            bool readsSource = false;
            // The columns of the sources before the current one, for a NATURAL join to match.
            std::set<std::string> leftColumnKeys;
            for (const FromClauseItem& item: select.fromClause) {
                const FromTableClause& source = item.table;
                if (qualifier && normalizeSqlIdentifier(source.alias ? *source.alias : source.tableName) !=
                                     normalizeSqlIdentifier(qualifier->tableName)) {
                    continue;
                }
                readsSource = true;
                if (source.derivedSelect || !source.tableFunctionArgs.empty()) {
                    return std::nullopt;
                }
                const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
                std::vector<std::string> sourceNames;
                if (context.activeCteTypedefByTableKey.contains(sourceKey)) {
                    if (!context.cteKeysNamingEveryColumn.contains(sourceKey)) {
                        return std::nullopt;
                    }
                    sourceNames = context.cteResultColumnNamesByTableKey.at(sourceKey);
                } else {
                    const auto tableIterator = context.sourceTableColumnsByNormalizedName.find(sourceKey);
                    if (tableIterator == context.sourceTableColumnsByNormalizedName.end()) {
                        return std::nullopt;
                    }
                    for (const SourceTableColumn& column: tableIterator->second) {
                        sourceNames.push_back(normalizeSqlIdentifier(column.sqlName));
                    }
                }
                // A bare `*` leaves out the columns a source joined `USING (…)` names, and the ones a
                // NATURAL one shares with the sources before it, as SQLite expands it; a `t.*` keeps them.
                std::set<std::string> mergedColumnKeys;
                if (!qualifier) {
                    if (item.leadingJoin == JoinKind::naturalInnerJoin ||
                        item.leadingJoin == JoinKind::naturalLeftJoin) {
                        mergedColumnKeys = leftColumnKeys;
                    }
                    for (const std::string& name: item.usingColumnNames) {
                        mergedColumnKeys.insert(normalizeSqlIdentifier(name));
                    }
                }
                for (std::string& name: sourceNames) {
                    if (mergedColumnKeys.contains(name)) {
                        continue;
                    }
                    leftColumnKeys.insert(name);
                    names.push_back(std::move(name));
                }
            }
            if (!readsSource) {
                return std::nullopt;
            }
            return names;
        }

        /**
         *  The CTE source of a compound arm's FROM a bare column name reads: the one naming that
         *  column, where no table of the FROM names it too.
         */
        std::optional<std::pair<std::string, std::string_view>>
        armBareCteColumnReference(const CodeGeneratorContext& context,
                                  const SelectNode& arm,
                                  const ColumnRefNode& columnRef) {
            const std::string columnKey = normalizeSqlIdentifier(columnRef.columnName);
            std::optional<std::string> cteKey;
            for (const FromClauseItem& item: arm.fromClause) {
                const FromTableClause& source = item.table;
                if (source.derivedSelect) {
                    return std::nullopt;
                }
                const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
                if (context.activeCteTypedefByTableKey.contains(sourceKey)) {
                    const std::optional<bool> namesColumn = context.cteNamesColumn(sourceKey, columnRef.columnName);
                    if (!namesColumn) {
                        return std::nullopt;
                    }
                    if (*namesColumn) {
                        if (cteKey && *cteKey != sourceKey) {
                            return std::nullopt;
                        }
                        cteKey = sourceKey;
                    }
                    continue;
                }
                const auto tableIterator = context.sourceTableColumnsByNormalizedName.find(sourceKey);
                if (tableIterator == context.sourceTableColumnsByNormalizedName.end()) {
                    return std::nullopt;
                }
                for (const SourceTableColumn& column: tableIterator->second) {
                    if (normalizeSqlIdentifier(column.sqlName) == columnKey) {
                        return std::nullopt;
                    }
                }
            }
            if (!cteKey) {
                return std::nullopt;
            }
            return std::pair<std::string, std::string_view>{*cteKey, columnRef.columnName};
        }

        /**
         *  The CTE and the column a reference of a compound arm reads where the arm takes it off an
         *  earlier CTE of its FROM: the one its qualifier names, the one source of the FROM, or for a
         *  bare name over several sources the CTE naming that column where no table of the FROM
         *  does. The context answers that only for the select being generated, which an arm no
         *  longer is once the body is.
         */
        std::optional<std::pair<std::string, std::string_view>>
        armCteColumnReference(const CodeGeneratorContext& context, const SelectNode& arm, const AstNode& valueNode) {
            const auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode);
            const auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode);
            if (qualifiedRef && qualifiedRef->schemaName) {
                return std::nullopt;
            }
            if (columnRef && arm.fromClause.size() > 1u) {
                return armBareCteColumnReference(context, arm, *columnRef);
            }
            for (const FromClauseItem& item: arm.fromClause) {
                const FromTableClause& source = item.table;
                const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
                if (source.derivedSelect || !context.activeCteTypedefByTableKey.contains(sourceKey)) {
                    continue;
                }
                if (qualifiedRef && normalizeSqlIdentifier(source.alias ? *source.alias : source.tableName) ==
                                        normalizeSqlIdentifier(qualifiedRef->tableName)) {
                    return std::pair<std::string, std::string_view>{sourceKey, qualifiedRef->columnName};
                }
                if (columnRef) {
                    return std::pair<std::string, std::string_view>{sourceKey, columnRef->columnName};
                }
            }
            return std::nullopt;
        }

        /**
         *  Whether a column `reference` of a compound arm of a CTE body may read a NULL: a column
         *  of its FROM the schema leaves nullable — the rowid alias holds none — or one a LEFT JOIN
         *  of the arm null-extends, a column of an earlier CTE read through a nullable field, and a
         *  reference nothing resolves — a column of an earlier CTE with no field too. A column of the
         *  CTE `cteKey` itself, which a recursive arm reads, holds a NULL only once another arm has
         *  brought one in: `n` of `SELECT n + 1 FROM c` over `SELECT 1` holds none.
         */
        bool armReferenceMayBeNull(const CodeGeneratorContext& context,
                                   const std::string& cteKey,
                                   const SelectNode& arm,
                                   const std::optional<SelectScopeColumns>& scope,
                                   const AstNode& reference) {
            if (scope && (scope->readsNullExtendedRow(reference) || scope->nullExtendedCteSourceColumn(reference))) {
                return true;
            }
            const SourceTableColumn* field =
                scope ? scope->resolve(reference) : context.findReferencedColumn(reference);
            if (field) {
                return field->nullable && !field->rowidAlias;
            }
            if (const auto cteColumn = armCteColumnReference(context, arm, reference)) {
                if (context.nullExtendedCteColumn(cteColumn->first, cteColumn->second)) {
                    return true;
                }
                const SourceTableColumn* cteField = context.cteColumnField(cteColumn->first, cteColumn->second);
                if (!cteField) {
                    // Only the CTE being generated has no field yet; an earlier CTE writes none for a
                    // column it gives a NULL: `w` of `d AS (SELECT NULL AS w)` holds one.
                    return cteColumn->first != cteKey;
                }
                return cteField->nullable && !cteField->rowidAlias;
            }
            return true;
        }

        /**
         *  Notes the columns of a compound CTE whose driving SELECT reads a field that holds no NULL
         *  but a later arm reads a column that does (`CodeGeneratorContext::nullExtendedCteColumns`).
         *  sqlite_orm types `column<cte_0>(&U::x)` by the field of the first arm alone, so
         *  `WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t)` read the NULL of a
         *  nullable `t.a` back as 0 (card 743); a select reading such a column widens it the way it
         *  widens one a LEFT JOIN null-extends. A later arm answers over its own FROM: a column the
         *  schema leaves nullable — the rowid alias holds no NULL — or one a LEFT JOIN of that arm
         *  null-extends, or a column of an earlier CTE read through a nullable field. An arm computing
         *  the column — the driving one too — answers the way a compound the caller reads widens it
         *  (`resultNeedsAsOptional` over the scope of the arm): the field the body writes for
         *  `a > 1` is the `bool` sqlite_orm types the comparison as, so
         *  `WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT 1 FROM t)` read the NULL of a
         *  nullable `a` back as false (card 709). So does a NULL arm: `SELECT 'q' AS v UNION ALL
         *  SELECT NULL` read the NULL back as "" (card 736).
         */
        void noteCompoundArmNullableCteColumns(CodeGeneratorContext& context,
                                               const std::string& cteKey,
                                               const CompoundSelectNode& compound,
                                               const std::vector<std::optional<std::string>>& widenedCppTypes) {
            const auto namesIterator = context.cteResultColumnNamesByTableKey.find(cteKey);
            if (namesIterator == context.cteResultColumnNamesByTableKey.end()) {
                return;
            }
            const std::vector<std::string>& columnNames = namesIterator->second;
            // A column the driving arm gives a literal or a CASE is typed by the code it is
            // generated as: `'q' AS v` is read back as an `std::string`, `1 AS v` as an `int` (card
            // 736), and a CASE as the `R` of its `case_<R>` (card 751) — or as the type a later arm
            // widens it to: `1 AS v UNION SELECT a + 0.5` is a `double` (card 753).
            std::map<std::string, SourceTableColumn> drivingLiteralFields;
            if (const auto* drivingArm = compound.selects.empty()
                                             ? nullptr
                                             : dynamic_cast<const SelectNode*>(compound.selects.front().get())) {
                const auto drivingColumns = starSpelledOutResultColumns(context, *drivingArm);
                if (drivingColumns && drivingColumns->size() == columnNames.size()) {
                    for (size_t columnIndex = 0; columnIndex < columnNames.size(); ++columnIndex) {
                        const std::string columnKey = cteKey + "|" + columnNames[columnIndex];
                        const AstNode& drivingColumn = *drivingColumns->at(columnIndex).expression;
                        std::optional<std::string> cppType = literalArmCppType(drivingColumn);
                        if (const auto* caseNode = dynamic_cast<const CaseNode*>(&generatedOperandNode(drivingColumn));
                            !cppType && caseNode) {
                            cppType = caseResultCppType(*caseNode, context);
                        }
                        if (cppType && columnIndex < widenedCppTypes.size() && widenedCppTypes[columnIndex]) {
                            cppType = widenedCppTypes[columnIndex];
                        }
                        if (cppType) {
                            drivingLiteralFields[columnKey] =
                                SourceTableColumn{columnNames[columnIndex], std::move(*cppType)};
                        }
                    }
                }
            }
            for (size_t armIndex = 0; armIndex < compound.selects.size(); ++armIndex) {
                const auto* arm = dynamic_cast<const SelectNode*>(compound.selects[armIndex].get());
                if (!arm) {
                    continue;
                }
                const auto armColumns = starSpelledOutResultColumns(context, *arm);
                if (!armColumns || armColumns->size() != columnNames.size()) {
                    continue;
                }
                // An arm with no FROM names no scope, and its references are read over the one the
                // context stands in, as the widening of a compound reads them.
                std::optional<SelectScopeColumns> scope;
                ReferencedColumnResolver resolveColumn = [&context](const AstNode& argument) {
                    return context.findReferencedColumn(argument);
                };
                NullExtendedReference readsNullExtendedRow = [](const AstNode&) {
                    return false;
                };
                if (!arm->fromClause.empty()) {
                    scope.emplace(*arm, context);
                    resolveColumn = scope->resolver();
                    readsNullExtendedRow = scope->nullExtension();
                }
                for (size_t columnIndex = 0; columnIndex < columnNames.size(); ++columnIndex) {
                    const std::string columnKey = cteKey + "|" + columnNames[columnIndex];
                    const AstNode& armValue = generatedOperandNode(*armColumns->at(columnIndex).expression);
                    // A NULL arm is generated as `nullptr`, which a compound the caller reads takes
                    // as the `std::nullptr_t` it is, so the widening leaves it be; the column of the
                    // CTE is typed by the first arm all the same and read its NULL back as "" (card
                    // 736). A literal or a CASE of the driving arm is read as a field by every arm:
                    // `CASE WHEN a > 1 THEN 1 END` — the driving arm itself too — answers NULL where
                    // it takes no branch, and read it back as 0 (card 756), and so did `a + 1` over a
                    // nullable `a` (card 759). An arm computing the column widens it only where
                    // `resultNeedsAsOptional` answers so. Under a literal of the driving arm only
                    // what the arm computes counts, not how it is typed: `abs(a)` and `max(x)` are
                    // typed `std::unique_ptr`, which holds the NULL `resultNeedsAsOptional` leaves
                    // be, but the column is typed `int` by the literal and read it back as 0 (card
                    // 759); `n + 1` of a recursive CTE over `SELECT 1` computes no NULL.
                    const bool nullArm = dynamic_cast<const NullLiteralNode*>(&armValue) != nullptr;
                    const bool columnArm = dynamic_cast<const ColumnRefNode*>(&armValue) ||
                                           dynamic_cast<const QualifiedColumnRefNode*>(&armValue);
                    const SourceTableColumn* field = nullptr;
                    const auto literalIterator = drivingLiteralFields.find(columnKey);
                    const bool drivingLiteral = literalIterator != drivingLiteralFields.end();
                    if (drivingLiteral) {
                        field = &literalIterator->second;
                    } else if (const auto fieldIterator = context.cteColumnFields.find(columnKey);
                               fieldIterator != context.cteColumnFields.end()) {
                        field = &fieldIterator->second;
                    }
                    if (!field || field->nullable || context.nullExtendedCteColumns.contains(columnKey)) {
                        continue;
                    }
                    if (!columnArm) {
                        bool armMayBeNull = nullArm;
                        if (!nullArm && drivingLiteral) {
                            armMayBeNull = expressionMayBeNull(armValue, [&](const AstNode& reference) {
                                return armReferenceMayBeNull(context, cteKey, *arm, scope, reference);
                            });
                        } else if (!nullArm) {
                            armMayBeNull =
                                resultNeedsAsOptional(armValue, context, resolveColumn, readsNullExtendedRow);
                        }
                        if (armMayBeNull) {
                            context.nullExtendedCteColumns[columnKey] = *field;
                        }
                        continue;
                    }
                    // The driving arm reads its column through the field the body writes for it,
                    // which carries the NULL of the column itself.
                    if (armIndex == 0 || !scope) {
                        continue;
                    }
                    const SourceTableColumn* armField = scope->resolve(armValue);
                    bool armReadsNullExtendedCteColumn = false;
                    if (!armField) {
                        if (const auto cteColumn = armCteColumnReference(context, *arm, armValue)) {
                            armField = context.cteColumnField(cteColumn->first, cteColumn->second);
                            // An earlier CTE writes no field for a column it gives a NULL: `w` of
                            // `d AS (SELECT NULL AS w)` read back as 0 under `SELECT 1 AS v` (card 762).
                            armReadsNullExtendedCteColumn =
                                context.nullExtendedCteColumn(cteColumn->first, cteColumn->second) != nullptr ||
                                (!armField && cteColumn->first != cteKey);
                        }
                    }
                    const bool armHoldsNull = scope->readsNullExtendedRow(armValue) || armReadsNullExtendedCteColumn ||
                                              scope->nullExtendedCteSourceColumn(armValue) ||
                                              (armField && armField->nullable && !armField->rowidAlias);
                    if (armHoldsNull) {
                        context.nullExtendedCteColumns[columnKey] = *field;
                    }
                }
            }
        }

        /**
         *  The SELECTs a statement reads its rows from: the statement itself, or each arm of a
         *  compound one. None for any other statement.
         */
        std::vector<const SelectNode*> statementSelects(const AstNode* statement) {
            std::vector<const SelectNode*> selects;
            if (const auto* select = dynamic_cast<const SelectNode*>(statement)) {
                selects.push_back(select);
            } else if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(statement)) {
                for (const auto& arm: compound->selects) {
                    if (const auto* armSelect = dynamic_cast<const SelectNode*>(arm.get())) {
                        selects.push_back(armSelect);
                    }
                }
            }
            return selects;
        }

        /**
         *  Whether a SELECT of the body of CTE `reader` reads CTE `cteKey` through a star: `*` of a
         *  FROM reading it, or a `y.*` of `FROM c AS y`, as `d AS (SELECT * FROM c)` does.
         */
        bool cteBodyReadsCteThroughStar(const CommonTableExpression& reader, const std::string& cteKey) {
            for (const SelectNode* select: statementSelects(reader.query.get())) {
                std::set<std::string> cteQualifiers;
                for (const FromClauseItem& item: select->fromClause) {
                    if (!item.table.derivedSelect && normalizeSqlIdentifier(item.table.tableName) == cteKey) {
                        cteQualifiers.insert(
                            normalizeSqlIdentifier(item.table.alias ? *item.table.alias : item.table.tableName));
                    }
                }
                for (const SelectColumn& column: select->columns) {
                    const auto* star = dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
                    if (!cteQualifiers.empty() &&
                        (!column.expression || (star && !star->schemaName &&
                                                cteQualifiers.contains(normalizeSqlIdentifier(star->tableName))))) {
                        return true;
                    }
                }
            }
            return false;
        }

        /** The SELECT naming the columns of CTE `cte`: its body, or the first arm of a compound one. */
        const SelectNode* cteAnchorSelect(const CommonTableExpression& cte) {
            if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(cte.query.get())) {
                return compound->selects.empty() ? nullptr
                                                 : dynamic_cast<const SelectNode*>(compound->selects[0].get());
            }
            return dynamic_cast<const SelectNode*>(cte.query.get());
        }

        /**
         *  Whether CTE `cte`, with no column list, renames a column it reads by `AS`: `id AS k` of
         *  `SELECT id AS k, x FROM u`. sqlite_orm names such a column by the member it reads, `id`,
         *  where SQLite names it `k`.
         */
        bool cteRenamesColumnReference(const CommonTableExpression& cte) {
            if (!cte.columnNames.empty()) {
                return false;
            }
            const SelectNode* anchorSelect = cteAnchorSelect(cte);
            if (!anchorSelect) {
                return false;
            }
            return std::any_of(
                anchorSelect->columns.begin(),
                anchorSelect->columns.end(),
                [](const SelectColumn& column) {
                    if (column.alias.empty()) {
                        return false;
                    }
                    std::string columnName;
                    if (const auto* columnRef = dynamic_cast<const ColumnRefNode*>(column.expression.get())) {
                        columnName = columnRef->columnName;
                    } else if (const auto* qualifiedRef =
                                   dynamic_cast<const QualifiedColumnRefNode*>(column.expression.get())) {
                        columnName = qualifiedRef->columnName;
                    } else {
                        return false;
                    }
                    return normalizeSqlIdentifier(columnName) != normalizeSqlIdentifier(column.alias);
                });
        }

        /**
         *  The names SQLite gives the result columns of CTE `cte` that are expressions with no
         *  alias, normalized: `x + 1` of `SELECT id, x + 1 FROM u`. `list` is the column list
         *  `cteColumnList` names every column of the CTE with.
         */
        std::set<std::string> cteExpressionColumnNames(const CommonTableExpression& cte, const CteColumnList& list) {
            const SelectNode* anchorSelect = dynamic_cast<const SelectNode*>(cte.query.get());
            if (auto* compound = dynamic_cast<const CompoundSelectNode*>(cte.query.get())) {
                anchorSelect =
                    compound->selects.empty() ? nullptr : dynamic_cast<const SelectNode*>(compound->selects[0].get());
            }
            std::set<std::string> names;
            if (!anchorSelect || anchorSelect->columns.size() != list.names.size()) {
                return names;
            }
            for (size_t columnIndex = 0; columnIndex < anchorSelect->columns.size(); ++columnIndex) {
                const SelectColumn& column = anchorSelect->columns[columnIndex];
                const AstNode* expression = column.expression.get();
                if (column.alias.empty() && !dynamic_cast<const ColumnRefNode*>(expression) &&
                    !dynamic_cast<const QualifiedColumnRefNode*>(expression)) {
                    names.insert(normalizeSqlIdentifier(list.names[columnIndex]));
                }
            }
            return names;
        }

        /**
         *  Whether `select` reads CTE `cteKey` through a star only a column list of the CTE lets the
         *  code spell out: one `selectResultColumns` spells out under `listed`, the CTE named by that
         *  list, and not under `unlisted`.
         */
        bool selectReadsCteThroughListedStar(const CodeGeneratorContext& unlisted,
                                             const CodeGeneratorContext& listed,
                                             const SelectNode& select,
                                             const std::string& cteKey) {
            std::set<std::string> cteQualifiers;
            for (const FromClauseItem& item: select.fromClause) {
                if (!item.table.derivedSelect && normalizeSqlIdentifier(item.table.tableName) == cteKey) {
                    cteQualifiers.insert(
                        normalizeSqlIdentifier(item.table.alias ? *item.table.alias : item.table.tableName));
                }
            }
            if (cteQualifiers.empty()) {
                return false;
            }
            std::vector<CodegenWarning> ignoredWarnings;
            return selectResultColumns(listed, select, ignoredWarnings).size() !=
                   selectResultColumns(unlisted, select, ignoredWarnings).size();
        }

    }

    WithCodeGenerator::WithCodeGenerator(CodeGenerator& coordinator, CodeGeneratorContext& context) :
        coordinator(coordinator), context(context) {}

    CodeGenResult WithCodeGenerator::generateWithQuery(const WithQueryNode& withQueryNode) {
        std::vector<CodegenWarning> warnings;
        std::vector<DecisionPoint> allDecisionPoints;

        struct ClearActiveCteMap {
            CodeGeneratorContext* context;
            ~ClearActiveCteMap() {
                context->activeCteTypedefByTableKey.clear();
                context->cteBaseStructByKey.clear();
                context->cteColumnNamesByTableKey.clear();
                context->cteResultColumnNamesByTableKey.clear();
                context->cteKeysNamingEveryColumn.clear();
                context->cteColumnMemberByPipeKey.clear();
                context->nullExtendedCteColumns.clear();
                context->cteColumnFields.clear();
                context->activeWithCteStyle.reset();
                context->withCteLegacyColVarByPipeKey.clear();
                context->withCteCpp20MonikerVarByCteKey.clear();
                context->withCteCpp20ColVarByPipeKey.clear();
                context->withCteIndexedColVarByPipeKey.clear();
                context->pendingAnchorCteBindings.clear();
                context->cpp20TableAliasDeclarations.clear();
            }
        } clearGuard{&this->context};

        this->context.activeCteTypedefByTableKey.clear();

        const auto& ctes = withQueryNode.clause.tables;
        std::vector<CteColumnList> cteColumnLists;
        cteColumnLists.reserve(ctes.size());
        for (const auto& cte: ctes) {
            cteColumnLists.push_back(cteColumnList(this->context, withQueryNode.clause, cte));
        }
        // The names SQLite gives the repeated columns of each CTE with no column list (`id:1`).
        std::vector<std::set<std::string>> renamedColumnNames(ctes.size());
        // Whether a CTE names a column in the SQL sqlite_orm writes other than SQLite does (card 741).
        std::vector<bool> renamesColumns(ctes.size());

        std::string withStyle = "indexed_typedef";
        if (policyEquals(this->context.codeGenPolicy, "with_cte_style", "legacy_colalias")) {
            withStyle = "legacy_colalias";
        } else if (cpp20Allowed(this->context.codeGenPolicy) &&
                   policyEquals(this->context.codeGenPolicy, "with_cte_style", "cpp20_monikers")) {
            withStyle = "cpp20_monikers";
        }

        if (withStyle == "legacy_colalias") {
            const bool badForLegacy = ctes.size() != 1u || cteColumnLists.front().names.empty();
            if (badForLegacy) {
                warnings.push_back(
                    "WITH: legacy_colalias needs one CTE with an explicit column list; using indexed_typedef");
                withStyle = "indexed_typedef";
            }
        } else if (withStyle == "cpp20_monikers" && ctes.size() != 1u) {
            warnings.push_back("WITH: cpp20_monikers currently supports a single CTE; using indexed_typedef");
            withStyle = "indexed_typedef";
        }

        this->context.activeWithCteStyle = withStyle;

        std::vector<std::string> cteTypedefIds(ctes.size());
        for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
            if (withStyle == "legacy_colalias") {
                std::string base = toCppIdentifier(ctes[cteIndex].cteName);
                std::string id = base;
                for (size_t counter = 2;; ++counter) {
                    bool clash = false;
                    for (size_t priorCteIndex = 0; priorCteIndex < cteIndex; ++priorCteIndex) {
                        if (cteTypedefIds[priorCteIndex] == id) {
                            clash = true;
                            break;
                        }
                    }
                    if (!clash) {
                        break;
                    }
                    id = base + "_" + std::to_string(counter);
                }
                cteTypedefIds[cteIndex] = id;
            } else {
                cteTypedefIds[cteIndex] = "cte_" + std::to_string(cteIndex);
            }
        }

        for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
            this->context.activeCteTypedefByTableKey[normalizeSqlIdentifier(ctes[cteIndex].cteName)] =
                cteTypedefIds[cteIndex];
        }

        this->context.withCteLegacyColVarByPipeKey.clear();
        this->context.withCteCpp20MonikerVarByCteKey.clear();
        this->context.withCteCpp20ColVarByPipeKey.clear();
        this->context.withCteIndexedColVarByPipeKey.clear();
        this->context.pendingAnchorCteBindings.clear();

        // The alias variable every column of a CTE's column list is declared as, by column index.
        // A declaration names each column by its index; the `...ColVarByPipeKey` maps only resolve
        // a column a query refers to, and SQLite resolves a name two columns share, as `a` in
        // `c(a, A)`, to the first of them, so those maps keep the first variable of a name.
        std::vector<std::vector<std::string>> columnVariables(ctes.size());
        // The part of each of those variables that names its column, which the variable is built
        // from and which is checked for two columns C++ spells alike.
        std::vector<std::vector<std::string>> columnNameParts(ctes.size());
        // Declares the alias variable of every column of the column list of one CTE, in the style
        // the statement is generated in.
        auto declareColumnVariables = [&](size_t cteIndex) {
            const std::string cteKey = normalizeSqlIdentifier(ctes[cteIndex].cteName);
            const std::string variablePrefix =
                toCppIdentifier(ctes[cteIndex].cteName) + (withStyle == "legacy_colalias" ? "_" : "__");
            for (const auto& columnName: cteColumnLists[cteIndex].names) {
                const std::string pipe = cteKey + "|" + normalizeSqlIdentifier(columnName);
                columnNameParts[cteIndex].push_back(toCppIdentifier(columnName));
                const std::string variable = variablePrefix + columnNameParts[cteIndex].back();
                columnVariables[cteIndex].push_back(variable);
                if (withStyle == "legacy_colalias") {
                    this->context.withCteLegacyColVarByPipeKey.emplace(pipe, variable);
                } else if (withStyle == "cpp20_monikers") {
                    this->context.withCteCpp20ColVarByPipeKey.emplace(pipe, variable);
                } else {
                    this->context.withCteIndexedColVarByPipeKey.emplace(pipe, variable);
                }
            }
        };
        for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
            declareColumnVariables(cteIndex);
        }

        if (withStyle == "cpp20_monikers") {
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                const std::string normalizedCteTableKey = normalizeSqlIdentifier(ctes[cteIndex].cteName);
                std::string base = toCppIdentifier(ctes[cteIndex].cteName) + "_cte";
                std::string mon = base;
                for (size_t counter = 2;; ++counter) {
                    bool clash = false;
                    for (const auto& kv: this->context.withCteCpp20MonikerVarByCteKey) {
                        if (kv.second == mon) {
                            clash = true;
                            break;
                        }
                    }
                    if (!clash) {
                        break;
                    }
                    mon = base + "_" + std::to_string(counter);
                }
                this->context.withCteCpp20MonikerVarByCteKey[normalizedCteTableKey] = mon;
            }
        }

        if (withStyle == "cpp20_monikers") {
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                const std::string key = normalizeSqlIdentifier(ctes[cteIndex].cteName);
                this->context.activeCteTypedefByTableKey[key] = this->context.withCteCpp20MonikerVarByCteKey[key];
            }
        }

        this->context.cteBaseStructByKey.clear();
        this->context.cteColumnNamesByTableKey.clear();
        this->context.cteResultColumnNamesByTableKey.clear();
        this->context.cteKeysNamingEveryColumn.clear();
        this->context.cteColumnMemberByPipeKey.clear();
        this->context.nullExtendedCteColumns.clear();
        this->context.cteColumnFields.clear();
        // Notes the names of the result columns of one CTE, and whether they name every column, off
        // its column list or else its driving SELECT, whose star stands for the columns of the
        // sources it reads.
        auto noteResultColumnNames = [&](size_t cteIndex) {
            const std::string cteKey = normalizeSqlIdentifier(ctes[cteIndex].cteName);
            const SelectNode* anchorSelect = cteAnchorSelect(ctes[cteIndex]);
            // A compound CTE takes the names of its columns from its first SELECT, as a view does.
            std::vector<std::string>& resultColumnNames = this->context.cteResultColumnNamesByTableKey[cteKey];
            resultColumnNames.clear();
            bool namesEveryColumn = false;
            if (!cteColumnLists[cteIndex].names.empty()) {
                for (const auto& columnName: cteColumnLists[cteIndex].names) {
                    resultColumnNames.push_back(normalizeSqlIdentifier(columnName));
                }
                namesEveryColumn = true;
            } else if (anchorSelect) {
                namesEveryColumn = true;
                for (const auto& column: anchorSelect->columns) {
                    if (!column.alias.empty()) {
                        resultColumnNames.push_back(toLowerAscii(stripColumnAliasQuotes(column.alias)));
                    } else if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(column.expression.get())) {
                        resultColumnNames.push_back(normalizeSqlIdentifier(columnRef->columnName));
                    } else if (auto* qualifiedRef =
                                   dynamic_cast<const QualifiedColumnRefNode*>(column.expression.get())) {
                        resultColumnNames.push_back(normalizeSqlIdentifier(qualifiedRef->columnName));
                    } else if (!column.expression ||
                               dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get())) {
                        // A star carries the columns of the sources it reads: `SELECT * FROM orders`
                        // has no `nick` where `orders` declares none.
                        const auto starNames =
                            starColumnNames(this->context,
                                            *anchorSelect,
                                            dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get()));
                        if (starNames) {
                            resultColumnNames.insert(resultColumnNames.end(), starNames->begin(), starNames->end());
                        } else {
                            namesEveryColumn = false;
                        }
                    } else {
                        namesEveryColumn = false;
                    }
                }
            }
            // SQLite renames a repeated column name — the second `v` is `v:1` — so a CTE with no
            // column list reading `t.id` and `c.id` carries `id` and `id:1`, and a `*` over it reads
            // both (card 742). A column list is renamed so by `cteColumnList` already.
            if (cteColumnLists[cteIndex].names.empty() && namesEveryColumn) {
                renamedColumnNames[cteIndex] = renameRepeatedColumnNames(resultColumnNames);
            }
            if (namesEveryColumn) {
                this->context.cteKeysNamingEveryColumn.insert(cteKey);
            }
        };
        for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
            const std::string cteKey = normalizeSqlIdentifier(ctes[cteIndex].cteName);
            if (!cteColumnLists[cteIndex].names.empty()) {
                this->context.cteColumnNamesByTableKey[cteKey] = cteColumnLists[cteIndex].names;
            }
            noteResultColumnNames(cteIndex);
            const SelectNode* anchorSelect = cteAnchorSelect(ctes[cteIndex]);
            if (anchorSelect && !anchorSelect->fromClause.empty()) {
                const auto& firstFrom = anchorSelect->fromClause[0].table;
                auto fromKey = normalizeSqlIdentifier(firstFrom.tableName);
                if (this->context.activeCteTypedefByTableKey.find(fromKey) ==
                    this->context.activeCteTypedefByTableKey.end()) {
                    this->context.cteBaseStructByKey[cteKey] = this->context.structNameForTable(firstFrom.tableName);
                }
            }
        }

        std::vector<std::string> innerCodes;
        innerCodes.reserve(ctes.size());
        // The explicit column references of each CTE with no column list whose driving SELECT
        // reads a column through a table alias: the member pointer of that column, `std::ignore`
        // for the rest, which keep the name and the reference sqlite_orm gives them anyway.
        std::vector<std::vector<std::string>> aliasColumnMemberLists(ctes.size());
        for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
            const auto& cte = ctes[cteIndex];
            // The types the driving SELECT of a compound body widens its columns to, which the
            // fields of those columns carry, and the types a select reading the CTE reads back the
            // columns it leaves as written through (`cteDrivingWidenedColumns`).
            std::vector<std::optional<std::string>> drivingWidenedColumnCppTypes;
            std::vector<std::optional<std::string>> drivingReadBackColumnCppTypes;
            // The NULLs of the driving SELECT of a compound body no type is named for
            // (`CteDrivingNullColumns::untypedNulls`).
            std::vector<const AstNode*> untypedDrivingNulls;
            // sqlite_orm reads `column<c>(&T::x)` off the first column of `c` named by that member,
            // so a CTE with no column list whose driving SELECT reads two of its columns through one
            // member — both sides of a self-join, a CTE beside the table it reads — would hand out
            // the first column for the second. Its body is generated again with the names of its
            // columns as its column list, the way an expression named by `AS` is.
            auto generateBody = [&]() {
                this->context.pendingAnchorCteBindings.clear();
                // cpp20_monikers names the CTE columns in the moniker call (e_cte(e__id, …)); adding
                // `>>= e__id` in the driving SELECT too would name them twice. Other styles need the
                // anchor `>>=` bindings to name the columns.
                if (!cteColumnLists[cteIndex].names.empty() && withStyle != "cpp20_monikers") {
                    this->context.pendingAnchorCteBindings = columnVariables[cteIndex];
                }
                this->context.anchorCteAliasColumnMembers.clear();
                this->context.collectingAnchorCteAliasColumnMembers = cteColumnLists[cteIndex].names.empty();
                this->context.anchorCteRepeatsMember = false;
                this->context.anchorCteKey = normalizeSqlIdentifier(cte.cteName);
                this->context.pendingCteDrivingSelect = true;
                if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(cte.query.get())) {
                    CteDrivingNullColumns drivingNullColumns = cteDrivingNullColumns(*compound, this->context);
                    this->context.pendingCteDrivingNullColumnCppTypes = std::move(drivingNullColumns.cppTypes);
                    untypedDrivingNulls = std::move(drivingNullColumns.untypedNulls);
                    CteDrivingWidenedColumns drivingWidenedColumns = cteDrivingWidenedColumns(*compound, this->context);
                    drivingWidenedColumnCppTypes = std::move(drivingWidenedColumns.cppTypes);
                    drivingReadBackColumnCppTypes = std::move(drivingWidenedColumns.readBackCppTypes);
                    this->context.pendingCteDrivingWidenedColumnCppTypes = drivingWidenedColumnCppTypes;
                    this->context.cteBodyLiteralArms = std::move(drivingWidenedColumns.literalArms);
                }
                auto generated = this->coordinator.tryCodegenSelectLikeSubquery(*cte.query, /*cteBodySelect=*/true);
                this->context.pendingAnchorCteBindings.clear();
                this->context.pendingCteDrivingSelect = false;
                this->context.pendingCteDrivingNullColumnCppTypes.clear();
                this->context.pendingCteDrivingWidenedColumnCppTypes.clear();
                this->context.cteBodyLiteralArms = {};
                this->context.collectingAnchorCteAliasColumnMembers = false;
                return generated;
            };
            // A star over an earlier CTE the statement gave a column list below names every column
            // of this one too, as `d AS (SELECT * FROM c)` over `c AS (SELECT id, x + 1 FROM u)`.
            if (cteColumnLists[cteIndex].names.empty() &&
                !this->context.cteKeysNamingEveryColumn.contains(normalizeSqlIdentifier(cte.cteName))) {
                noteResultColumnNames(cteIndex);
            }
            // A `d.*` of an earlier CTE beside an expression named by `AS` is listed only now, once
            // the columns of `d` are named: the lists were first taken before any CTE was read.
            if (cte.columnNames.empty() && cteColumnLists[cteIndex].names.empty()) {
                if (CteColumnList list = cteColumnList(this->context, withQueryNode.clause, cte); !list.names.empty()) {
                    this->context.cteColumnNamesByTableKey[normalizeSqlIdentifier(cte.cteName)] = list.names;
                    cteColumnLists[cteIndex] = std::move(list);
                    declareColumnVariables(cteIndex);
                    noteResultColumnNames(cteIndex);
                }
            }
            std::optional<CodeGeneratorContext> beforeBody;
            if (cteColumnLists[cteIndex].names.empty()) {
                beforeBody = this->context;
            }
            auto part = generateBody();
            // sqlite_orm finds `column<c>(&U::id)` by the name of the column the member maps, so a CTE
            // reading `t.id` and `c.id` hands out `t.id` for both, and the names SQLite gives them,
            // `id` and `id:1`, have to be its column list as well (card 742). A CTE renaming a column
            // by `AS` - `id AS k` - names it `id` in the SQL sqlite_orm writes, so a join matching
            // columns by name, `USING (k)` or `NATURAL`, failed to prepare or matched no column and
            // answered every pair of rows (card 741): there its names are its column list too.
            // A CTE reading such a CTE with no column list, `d AS (SELECT k, x FROM c)`, names its
            // column `id` the same way, so it is taken to rename as well.
            renamesColumns[cteIndex] = cteRenamesColumnReference(cte);
            if (const SelectNode* anchorSelect = cteAnchorSelect(cte);
                !renamesColumns[cteIndex] && cte.columnNames.empty() && anchorSelect) {
                for (const auto& item: anchorSelect->fromClause) {
                    const std::string sourceKey = normalizeSqlIdentifier(item.table.tableName);
                    for (size_t earlierIndex = 0; !item.table.derivedSelect && earlierIndex < cteIndex;
                         ++earlierIndex) {
                        renamesColumns[cteIndex] =
                            renamesColumns[cteIndex] ||
                            (renamesColumns[earlierIndex] && cteColumnLists[earlierIndex].names.empty() &&
                             normalizeSqlIdentifier(ctes[earlierIndex].cteName) == sourceKey);
                    }
                }
            }
            const bool joinsRenamedColumnsByName = [&]() {
                if (!renamesColumns[cteIndex]) {
                    return false;
                }
                bool joins = statementJoinsCteByColumnNames(withQueryNode.statement.get(), cte.cteName);
                for (size_t laterIndex = cteIndex + 1; !joins && laterIndex < ctes.size(); ++laterIndex) {
                    joins = statementJoinsCteByColumnNames(ctes[laterIndex].query.get(), cte.cteName);
                }
                return joins;
            }();
            if (beforeBody && (this->context.anchorCteRepeatsMember || !renamedColumnNames[cteIndex].empty() ||
                               joinsRenamedColumnsByName)) {
                const std::string cteKey = normalizeSqlIdentifier(cte.cteName);
                CteColumnList list = cteColumnList(this->context, withQueryNode.clause, cte, /*namesEveryColumn=*/true);
                // A list naming a repeated column `id:1` takes the names the CTE noted, which say a
                // star's columns; with no such names an expression with no alias beside them is left to
                // be listed below, where its readers are known.
                if (!list.renamedNames.empty()) {
                    list = {};
                }
                if (list.names.empty() && this->context.cteKeysNamingEveryColumn.contains(cteKey)) {
                    // A star stands for the columns it reads, which only their normalized names say.
                    for (const auto& columnName: this->context.cteResultColumnNamesByTableKey.at(cteKey)) {
                        list.names.push_back(columnName);
                        list.spans.push_back(SourceSpan{});
                    }
                }
                if (!list.names.empty()) {
                    this->context = std::move(*beforeBody);
                    this->context.cteColumnNamesByTableKey[cteKey] = list.names;
                    cteColumnLists[cteIndex] = std::move(list);
                    declareColumnVariables(cteIndex);
                    part = generateBody();
                }
            }
            // An expression with no alias is named by its text alone, so a CTE reading `x + 1` names
            // no column list and not every column: `c.*` over a LEFT JOIN bringing it in stayed
            // `asterisk<cte_0>()` and read a row with no match back as `NULL, 0`, and `c."x + 1"` -
            // in any clause, subquery or later CTE body - read a member `x___1` no struct has
            // (card 761). Where the statement reads the CTE so, its body is generated again with the
            // names SQLite gives its columns as its column list, as one beside an expression named by
            // `AS` is. Every other such CTE keeps its code.
            const std::string cteKey = normalizeSqlIdentifier(cte.cteName);
            if (beforeBody && cteColumnLists[cteIndex].names.empty() &&
                !this->context.cteKeysNamingEveryColumn.contains(cteKey)) {
                CteColumnList list = cteColumnList(this->context, withQueryNode.clause, cte, /*namesEveryColumn=*/true);
                std::vector<std::string> listedNames;
                for (const auto& columnName: list.names) {
                    listedNames.push_back(normalizeSqlIdentifier(columnName));
                }
                // Two columns of one text, `x + 1, x + 1`, are `x + 1` and `x + 1:1` to SQLite, which
                // the list names them as too (`cteColumnList`): a list repeating a name would read the
                // first for both, and a CTE given none read `NULL, NULL` of a row with no match back as
                // `0, 0` (card 765).
                const std::set<std::string> expressionNames = cteExpressionColumnNames(cte, list);
                const std::vector<const SelectNode*> readers = statementSelects(withQueryNode.statement.get());
                bool readsByName =
                    statementReadsCteColumnByName(withQueryNode.statement.get(), cteKey, expressionNames);
                // A later CTE reading this one through a star, `d AS (SELECT * FROM c)`, spells it out
                // only over the columns a list names, and `asterisk<cte_0>()` gave `d` no column a
                // select reading it could name: `column<cte_1>("id")` did not compile (card 764).
                for (size_t laterIndex = cteIndex + 1; !readsByName && laterIndex < ctes.size(); ++laterIndex) {
                    readsByName =
                        statementReadsCteColumnByName(ctes[laterIndex].query.get(), cteKey, expressionNames) ||
                        cteBodyReadsCteThroughStar(ctes[laterIndex], cteKey);
                }
                if (!expressionNames.empty() && (readsByName || !readers.empty())) {
                    CodeGeneratorContext unlisted = this->context;
                    CodeGenResult unlistedPart = part;
                    this->context = *beforeBody;
                    this->context.cteColumnNamesByTableKey[cteKey] = list.names;
                    this->context.cteResultColumnNamesByTableKey[cteKey] = listedNames;
                    this->context.cteKeysNamingEveryColumn.insert(cteKey);
                    cteColumnLists[cteIndex] = std::move(list);
                    renamedColumnNames[cteIndex] = cteColumnLists[cteIndex].renamedNames;
                    declareColumnVariables(cteIndex);
                    part = generateBody();
                    const bool readsByListedNames =
                        readsByName || std::any_of(readers.begin(), readers.end(), [&](const SelectNode* reader) {
                            return selectReadsCteThroughListedStar(unlisted, this->context, *reader, cteKey);
                        });
                    if (!readsByListedNames) {
                        this->context = std::move(unlisted);
                        part = std::move(unlistedPart);
                        cteColumnLists[cteIndex] = {};
                        renamedColumnNames[cteIndex].clear();
                        columnVariables[cteIndex].clear();
                        columnNameParts[cteIndex].clear();
                    }
                }
            }
            if (const auto namesIterator =
                    this->context.cteResultColumnNamesByTableKey.find(normalizeSqlIdentifier(cte.cteName));
                namesIterator != this->context.cteResultColumnNamesByTableKey.end() &&
                namesIterator->second.size() == drivingReadBackColumnCppTypes.size()) {
                for (size_t columnIndex = 0; columnIndex < drivingReadBackColumnCppTypes.size(); ++columnIndex) {
                    if (drivingReadBackColumnCppTypes[columnIndex]) {
                        this->context.cteColumnReadBackCppTypes[normalizeSqlIdentifier(cte.cteName) + "|" +
                                                                namesIterator->second[columnIndex]] =
                            *drivingReadBackColumnCppTypes[columnIndex];
                    }
                }
            }
            if (const auto* compound = dynamic_cast<const CompoundSelectNode*>(cte.query.get())) {
                noteCompoundArmNullableCteColumns(this->context,
                                                  normalizeSqlIdentifier(cte.cteName),
                                                  *compound,
                                                  drivingWidenedColumnCppTypes);
            }
            const auto& members = this->context.anchorCteAliasColumnMembers;
            if (std::any_of(members.begin(), members.end(), [](const std::string& m) {
                    return !m.empty();
                })) {
                for (const auto& member: members) {
                    aliasColumnMemberLists[cteIndex].push_back(member.empty() ? "std::ignore" : member);
                }
            }
            this->context.anchorCteAliasColumnMembers.clear();
            allDecisionPoints.insert(allDecisionPoints.end(),
                                     std::make_move_iterator(part.decisionPoints.begin()),
                                     std::make_move_iterator(part.decisionPoints.end()));
            warnings.insert(warnings.end(),
                            std::make_move_iterator(part.warnings.begin()),
                            std::make_move_iterator(part.warnings.end()));
            // sqlite_orm types a column of the CTE by its driving SELECT alone, so a NULL there no
            // type is named for reads the values the other arms give it back as `nullptr` (card 769).
            for (const AstNode* untypedNull: part.code.empty() ? std::vector<const AstNode*>{} : untypedDrivingNulls) {
                warnings.push_back(CodegenWarning{
                    "the NULL the first SELECT of CTE `" + cte.cteName +
                        "` gives this column is generated as `nullptr`: the values the other SELECTs give it share "
                        "no C++ type known here, and sqlite_orm types a column of a CTE by its first SELECT alone, "
                        "so every row reads it back as `nullptr`",
                    untypedNull->location,
                    4});
            }
            if (part.code.empty()) {
                // Without storage.with() nothing declares the CTE, so the outer statement would read
                // the CTE's name as a table: a struct no schema declares, or a table of the same name
                // the CTE shadows. The statement stands as a placeholder of its own instead, and the
                // decision points of the CTEs before it go with the code they were made for.
                CodeGenResult carried;
                carried.warnings = std::move(warnings);
                return unsupportedStatementPlaceholder(
                    this->context,
                    "WITH: CTE SELECT not mapped to sqlite_orm",
                    "the SELECT of CTE " + stripIdentifierQuotes(cte.cteName) +
                        " is not mapped to a sqlite_orm select(...) subexpression, so the statement reading it "
                        "is not generated",
                    *cte.query,
                    std::move(carried));
            }
            innerCodes.push_back(std::move(part.code));
        }

        // Every style declares one `constexpr` variable per column of a CTE's column list, named
        // after the CTE and the column, so two columns rewritten to the same C++ name declare it
        // twice.
        for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
            const auto& cte = ctes[cteIndex];
            const std::string owner = "CTE " + stripIdentifierQuotes(cte.cteName);
            std::map<std::string, std::string> aliasesByName;
            for (size_t columnNameIndex = 0; columnNameIndex < cteColumnLists[cteIndex].names.size();
                 ++columnNameIndex) {
                const SourceSpan nameSpan = columnNameIndex < cteColumnLists[cteIndex].spans.size()
                                                ? cteColumnLists[cteIndex].spans.at(columnNameIndex)
                                                : SourceSpan{};
                const std::string& columnName = cteColumnLists[cteIndex].names[columnNameIndex];
                const MemberDeclaration declaration = renamedColumnNames[cteIndex].contains(columnName) ||
                                                              cteColumnLists[cteIndex].renamedNames.contains(columnName)
                                                          ? MemberDeclaration::renamedCteColumnAlias
                                                          : MemberDeclaration::cteColumnAlias;
                if (auto warning = recordMemberName(owner,
                                                    stripIdentifierQuotes(columnName),
                                                    columnNameParts[cteIndex][columnNameIndex],
                                                    nameSpan,
                                                    aliasesByName,
                                                    declaration)) {
                    warnings.push_back(std::move(*warning));
                }
            }
        }

        std::string prelude;
        if (withStyle == "cpp20_monikers") {
            prelude = "using namespace sqlite_orm::literals;\n";
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                const std::string normalizedCteTableKey = normalizeSqlIdentifier(ctes[cteIndex].cteName);
                const std::string& monVar = this->context.withCteCpp20MonikerVarByCteKey[normalizedCteTableKey];
                prelude += "constexpr orm_cte_moniker auto " + monVar + " = " +
                           identifierToCppStringLiteral(ctes[cteIndex].cteName) + "_cte;\n";
            }
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                for (size_t columnNameIndex = 0; columnNameIndex < cteColumnLists[cteIndex].names.size();
                     ++columnNameIndex) {
                    const std::string& cvar = columnVariables[cteIndex][columnNameIndex];
                    prelude += "constexpr orm_column_alias auto " + cvar + " = " +
                               identifierToCppStringLiteral(cteColumnLists[cteIndex].names[columnNameIndex]) +
                               "_col;\n";
                }
            }
            warnings.push_back(
                "WITH: cpp20_monikers requires C++20, SQLITE_ORM_WITH_CPP20_ALIASES, and matching sqlite_orm");
        } else if (withStyle == "legacy_colalias") {
            prelude = "using namespace sqlite_orm::literals;\n";
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                prelude += "using " + cteTypedefIds[cteIndex] + " = decltype(" + std::to_string(cteIndex + 1) +
                           "_ctealias);\n";
            }
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                for (size_t columnNameIndex = 0; columnNameIndex < cteColumnLists[cteIndex].names.size();
                     ++columnNameIndex) {
                    const std::string& var = columnVariables[cteIndex][columnNameIndex];
                    prelude += "constexpr auto " + var + " = " + colaliasBuiltinSlot(columnNameIndex) + ";\n";
                }
            }
        } else {
            prelude = "using namespace sqlite_orm::literals;\n";
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                prelude += "using " + cteTypedefIds[cteIndex] + " = decltype(" + std::to_string(cteIndex + 1) +
                           "_ctealias);\n";
            }
            size_t globalColaliasSlot = 0;
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                for (const auto& variable: columnVariables[cteIndex]) {
                    prelude += "constexpr auto " + variable + " = " + colaliasBuiltinSlot(globalColaliasSlot++) + ";\n";
                }
            }
        }

        auto joinedAliasColumnMembers = [&](size_t cteIndex) {
            std::string joined;
            for (const auto& member: aliasColumnMemberLists[cteIndex]) {
                if (!joined.empty()) {
                    joined += ", ";
                }
                joined += member;
            }
            return joined;
        };
        auto buildCteExpression = [&](size_t cteIndex) -> std::string {
            std::string built;
            if (withStyle == "cpp20_monikers") {
                const std::string normalizedCteTableKey = normalizeSqlIdentifier(ctes[cteIndex].cteName);
                built = this->context.withCteCpp20MonikerVarByCteKey[normalizedCteTableKey] + "(";
                for (size_t cn = 0; cn < cteColumnLists[cteIndex].names.size(); ++cn) {
                    if (cn > 0) {
                        built += ", ";
                    }
                    built += columnVariables[cteIndex][cn];
                }
                built += joinedAliasColumnMembers(cteIndex);
                built += ")";
            } else if (withStyle == "legacy_colalias") {
                built = "cte<" + cteTypedefIds[cteIndex] + ">";
                if (!cteColumnLists[cteIndex].names.empty()) {
                    built += "(";
                    for (size_t cn = 0; cn < cteColumnLists[cteIndex].names.size(); ++cn) {
                        if (cn > 0) {
                            built += ", ";
                        }
                        built += identifierToCppStringLiteral(cteColumnLists[cteIndex].names[cn]);
                    }
                    built += ")";
                } else {
                    built += "()";
                }
            } else {
                built = "cte<" + cteTypedefIds[cteIndex] + ">";
                if (!cteColumnLists[cteIndex].names.empty()) {
                    built += "(";
                    for (size_t cn = 0; cn < cteColumnLists[cteIndex].names.size(); ++cn) {
                        if (cn > 0) {
                            built += ", ";
                        }
                        built += identifierToCppStringLiteral(cteColumnLists[cteIndex].names[cn]);
                    }
                    built += ")";
                } else {
                    built += "(" + joinedAliasColumnMembers(cteIndex) + ")";
                }
            }
            std::string asMethod = ".as(";
            if (ctes[cteIndex].materialization == CteMaterialization::materialized) {
                asMethod = ".as<sqlite_orm::materialized()>(";
                warnings.push_back("WITH: AS MATERIALIZED uses sqlite_orm::materialized() — requires C++20 and "
                                   "SQLITE_ORM_WITH_CPP20_ALIASES in the consuming project");
            } else if (ctes[cteIndex].materialization == CteMaterialization::notMaterialized) {
                asMethod = ".as<sqlite_orm::not_materialized()>(";
                warnings.push_back("WITH: AS NOT MATERIALIZED uses sqlite_orm::not_materialized() — requires C++20 and "
                                   "SQLITE_ORM_WITH_CPP20_ALIASES in the consuming project");
            }
            built += asMethod + innerCodes[cteIndex] + ")";
            return built;
        };

        std::string cteArgument;
        if (ctes.size() == 1) {
            cteArgument = buildCteExpression(0);
        } else {
            cteArgument = "std::make_tuple(";
            for (size_t cteIndex = 0; cteIndex < ctes.size(); ++cteIndex) {
                if (cteIndex > 0) {
                    cteArgument += ", ";
                }
                cteArgument += buildCteExpression(cteIndex);
            }
            cteArgument += ")";
        }

        const char* withApi = withQueryNode.clause.recursive ? "with_recursive" : "with";

        // C++20 table aliases are collected from the CTE bodies and from the outer statement alike,
        // so they are declared only once the outer statement is generated too.
        auto tableAliasDeclarations = [this]() {
            std::string declarations;
            for (const auto& tad: this->context.cpp20TableAliasDeclarations) {
                declarations += "constexpr orm_table_alias auto " + tad.variableName + " = " +
                                identifierToCppStringLiteral(tad.sqlAlias) + "_alias.for_<" + tad.baseStructName +
                                ">();\n";
            }
            this->context.cpp20TableAliasDeclarations.clear();
            return declarations;
        };

        const auto* outerSelect = dynamic_cast<const SelectNode*>(withQueryNode.statement.get());
        const auto* outerCompound = dynamic_cast<const CompoundSelectNode*>(withQueryNode.statement.get());
        const auto* outerInsert = dynamic_cast<const InsertNode*>(withQueryNode.statement.get());
        const auto* outerUpdate = dynamic_cast<const UpdateNode*>(withQueryNode.statement.get());
        const auto* outerDelete = dynamic_cast<const DeleteNode*>(withQueryNode.statement.get());

        if (outerSelect || outerCompound) {
            // A bare `SELECT *` outer must render as select(asterisk<T>()) so it nests into storage.with().
            this->context.withOuterSelect = true;
            const size_t outerPlaceholderMark = this->context.placeholderMark();
            auto outerResult = this->coordinator.generateNode(*withQueryNode.statement);
            warnings.insert(warnings.end(),
                            std::make_move_iterator(outerResult.warnings.begin()),
                            std::make_move_iterator(outerResult.warnings.end()));
            allDecisionPoints.insert(allDecisionPoints.end(),
                                     std::make_move_iterator(outerResult.decisionPoints.begin()),
                                     std::make_move_iterator(outerResult.decisionPoints.end()));

            const std::string rowsVariable = this->context.statementVariableName("rows");
            // A placeholder the outer SELECT handed back for the whole statement is a comment line
            // of its own and compiles — but only where a statement stands. Nested as the argument
            // of storage.with(…) it would be a comment where C++ expects an expression, so the wrap
            // is given up and the outer code is handed back as it is. A placeholder standing in an
            // expression slot is not this branch's to catch: the statement holding one is left out
            // whole by `CodeGenerator::generate`, wrapped or not.
            std::optional<std::string> outerArgOpt;
            if (!this->context.placeheldAsStatementSince(outerPlaceholderMark)) {
                outerArgOpt = extractStorageSelectArgument(outerResult.code, rowsVariable);
            }
            if (!outerArgOpt) {
                warnings.push_back(
                    "WITH: outer SELECT is not in the expected `auto rows = storage.select(...);` form; emitted "
                    "as plain outer codegen");
                this->context.activeCteTypedefByTableKey.clear();
                return CodeGenResult{outerResult.code, std::move(allDecisionPoints), std::move(warnings)};
            }

            std::string code = prelude + tableAliasDeclarations() + "auto " + rowsVariable + " = storage." +
                               std::string(withApi) + "(" + cteArgument + ", select(" + *outerArgOpt + "));";

            if (!this->context.suppressWithCteStyleDecisionPoint && ctes.size() == 1u) {
                const bool hasColumnList = !cteColumnLists[0].names.empty();
                const int dpId = this->context.nextDecisionPointId++;
                auto altCode = [this, &withQueryNode](const char* styleValue) {
                    CodeGenPolicy pol = policyWithOverride(this->context.codeGenPolicy, "with_cte_style", styleValue);
                    CodeGenerator gen;
                    gen.codeGenPolicy = &pol;
                    gen.context().suppressWithCteStyleDecisionPoint = true;
                    gen.context().statementVariableNames = this->context.statementVariableNames;
                    return gen.generate(static_cast<const AstNode&>(withQueryNode)).code;
                };
                // options lists every applicable style (the chosen one included). legacy_colalias
                // only applies when the CTE has an explicit column list.
                std::vector<Option> options;
                options.push_back(Option{"indexed_typedef",
                                         altCode("indexed_typedef"),
                                         "using cte_N + column<cte_N>(\"col\") (default sqlite2orm style)"});
                if (hasColumnList) {
                    options.push_back(Option{"legacy_colalias",
                                             altCode("legacy_colalias"),
                                             "using typedef from SQL CTE name + colalias_a… + column<T>(var)"});
                }
                if (cpp20Allowed(this->context.codeGenPolicy)) {
                    Option cpp20Moniker{"cpp20_monikers",
                                        altCode("cpp20_monikers"),
                                        "constexpr orm_cte_moniker / orm_table_alias + operator->* (C++20 sqlite_orm)"};
                    cpp20Moniker.minCppStandard = 20;
                    options.push_back(std::move(cpp20Moniker));
                }
                allDecisionPoints.push_back(DecisionPoint{dpId, "with_cte_style", withStyle, code, std::move(options)});
            }

            warnings.push_back(
                "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                "sqlite_orm::literals` scope for `_ctealias`");

            return CodeGenResult{std::move(code), std::move(allDecisionPoints), std::move(warnings)};
        }

        if (outerInsert || outerUpdate || outerDelete) {
            const size_t outerPlaceholderMark = this->context.placeholderMark();
            auto outerResult = this->coordinator.generateNode(*withQueryNode.statement);
            warnings.insert(warnings.end(),
                            std::make_move_iterator(outerResult.warnings.begin()),
                            std::make_move_iterator(outerResult.warnings.end()));
            allDecisionPoints.insert(allDecisionPoints.end(),
                                     std::make_move_iterator(outerResult.decisionPoints.begin()),
                                     std::make_move_iterator(outerResult.decisionPoints.end()));
            // `INSERT … SELECT` whose SELECT has no sqlite_orm form is placeheld as a whole
            // statement, which leaves `stripped` a non-empty comment line — and a comment is not
            // the second argument of storage.with(…) any more than it is the argument of select().
            // The wrap is given up for the same reason the outer SELECT gives it up, and the plain
            // DML, the placeholder line, is what the statement generates.
            std::string stripped;
            if (!this->context.placeheldAsStatementSince(outerPlaceholderMark)) {
                stripped = stripStoragePrefixAndTrailingSemicolon(outerResult.code);
            }
            if (stripped.empty()) {
                warnings.push_back(
                    "WITH … DML: outer statement codegen could not be wrapped in storage.with(); emitted plain "
                    "DML");
                this->context.activeCteTypedefByTableKey.clear();
                return CodeGenResult{outerResult.code, std::move(allDecisionPoints), std::move(warnings)};
            }
            std::string code = prelude + tableAliasDeclarations() + "storage." + std::string(withApi) + "(" +
                               cteArgument + ", " + stripped + ");";
            warnings.push_back(
                "WITH … DML: second argument omits the `storage.` prefix (sqlite_orm::with / with_recursive)");
            warnings.push_back(
                "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                "sqlite_orm::literals` scope for `_ctealias`");
            return CodeGenResult{std::move(code), std::move(allDecisionPoints), std::move(warnings)};
        }

        warnings.push_back(
            "WITH …: outer statement kind is not wrapped with storage.with() in sqlite2orm codegen; emitted as "
            "plain statement");
        this->context.activeCteTypedefByTableKey.clear();
        auto inner = this->coordinator.generateNode(*withQueryNode.statement);
        warnings.insert(warnings.end(),
                        std::make_move_iterator(inner.warnings.begin()),
                        std::make_move_iterator(inner.warnings.end()));
        allDecisionPoints.insert(allDecisionPoints.end(),
                                 std::make_move_iterator(inner.decisionPoints.begin()),
                                 std::make_move_iterator(inner.decisionPoints.end()));
        return CodeGenResult{inner.code, std::move(allDecisionPoints), std::move(warnings)};
    }

}  // namespace sqlite2orm
