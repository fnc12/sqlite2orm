#include "codegen_select_from.h"
#include "codegen_context.h"
#include "codegen_utils.h"
#include "correlated_alias_reads.h"
#include <sqlite2orm/utils.h>

#include <algorithm>
#include <optional>
#include <unordered_set>

namespace sqlite2orm {

    /**
     *  The join to generate for a FROM item. SQLite reads an ON or a USING after CROSS JOIN —
     *  and after a comma — the way it reads one after JOIN, and answers the rows of an inner
     *  join; `cross_join_t` takes no constraint at all, so a constrained CROSS JOIN is
     *  generated as the plain join whose form carries one. Everything that reads an item as a
     *  source the implicit FROM stands for asks here too: an item carrying a constraint is a
     *  join clause of its own, not one more source of a comma list.
     */
    JoinKind generatedJoinKind(const FromClauseItem& item) {
        if (item.leadingJoin == JoinKind::crossJoin && (item.onExpression || !item.usingColumnNames.empty())) {
            return JoinKind::joinPlain;
        }
        return item.leadingJoin;
    }

    namespace {

        /**
         *  The names of the columns the batch says `source` has, in the order it declares them:
         *  the columns of a table it creates, or every column of a CTE it names them all of.
         *  Nothing for a subquery, a table-valued function or a source whose columns it does not say.
         */
        std::optional<std::vector<std::string>> declaredSourceColumnNames(const CodeGeneratorContext& context,
                                                                          const FromTableClause& source) {
            if (source.derivedSelect || !source.tableFunctionArgs.empty()) {
                return std::nullopt;
            }
            const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
            if (context.activeCteTypedefByTableKey.contains(sourceKey)) {
                if (!context.cteKeysNamingEveryColumn.contains(sourceKey)) {
                    return std::nullopt;
                }
                const auto listIterator = context.cteColumnNamesByTableKey.find(sourceKey);
                return listIterator != context.cteColumnNamesByTableKey.end()
                           ? listIterator->second
                           : context.cteResultColumnNamesByTableKey.at(sourceKey);
            }
            const auto tableIterator = context.sourceTableColumnsByNormalizedName.find(sourceKey);
            if (tableIterator == context.sourceTableColumnsByNormalizedName.end()) {
                return std::nullopt;
            }
            std::vector<std::string> names;
            for (const SourceTableColumn& column: tableIterator->second) {
                names.push_back(column.sqlName);
            }
            return names;
        }

        /**
         *  The columns the NATURAL join at `joinIndex` matches on: the columns of its source that
         *  a source before it has too, in the order the joined source declares them. Nothing where
         *  the batch does not say the columns of every source up to the join.
         */
        std::optional<std::vector<std::string>> naturalJoinColumnNames(const CodeGeneratorContext& context,
                                                                       const std::vector<FromClauseItem>& fromClause,
                                                                       size_t joinIndex) {
            std::unordered_set<std::string> leftColumnKeys;
            for (size_t index = 0; index < joinIndex; ++index) {
                const auto names = declaredSourceColumnNames(context, fromClause.at(index).table);
                if (!names) {
                    return std::nullopt;
                }
                for (const std::string& name: *names) {
                    leftColumnKeys.insert(normalizeSqlIdentifier(name));
                }
            }
            auto rightNames = declaredSourceColumnNames(context, fromClause.at(joinIndex).table);
            if (!rightNames) {
                return std::nullopt;
            }
            std::erase_if(*rightNames, [&](const std::string& name) {
                return !leftColumnKeys.contains(normalizeSqlIdentifier(name));
            });
            return rightNames;
        }

        /**
         *  Whether a query enclosing the one at hand reads the table of struct `tableStruct` through
         *  a source sqlite_orm writes as the plain table: a correlated `t.col` of it comes out as the
         *  same `"t"."col"` as a column of a plain `"t"` the nearer FROM writes. A statement other
         *  than a SELECT keeps no sources and reads the one table it changes, plainly under an alias
         *  too: `DELETE FROM w WHERE EXISTS (… NATURAL JOIN w AS v WHERE v.y = w.y)` (card 773).
         */
        bool enclosingQueryReadsTablePlain(const CodeGeneratorContext& context, std::string_view tableStruct) {
            return std::any_of(context.enclosingColumnNameScopes.begin(),
                               context.enclosingColumnNameScopes.end(),
                               [&](const ColumnNameScope& scope) {
                                   const auto& written = scope.sourcesWrittenWithoutAlias;
                                   if (!scope.columnSources) {
                                       return scope.structName == tableStruct;
                                   }
                                   return std::any_of(
                                       scope.columnSources->begin(),
                                       scope.columnSources->end(),
                                       [&](const ColumnSource& source) {
                                           return !source.cteTableKey && source.structName == tableStruct &&
                                                  (!source.alias ||
                                                   std::find(written.begin(),
                                                             written.end(),
                                                             source.alias->ormAliasType) != written.end());
                                       });
                               });
        }

    }  // namespace

    /**
     *  Whether the NATURAL join at `joinIndex` of an aliased table is written as
     *  `join<alias_b<T>>(on(…))` over the columns it matches on. `natural_join<alias_b<T>>()`
     *  serializes as a plain `NATURAL JOIN "t"`, so its columns name the plain table, and where an
     *  enclosing query reads that table plainly too a correlated `t.col` names the nearer row:
     *  `EXISTS (SELECT 1 FROM c NATURAL JOIN w AS v WHERE v.y = w.y)` under `FROM w` came out as
     *  `WHERE "w"."y" = "w"."y"`, true of every row (card 773). The ON keeps the alias and answers
     *  the rows of the NATURAL join. Only where the batch says the columns of every source up to
     *  the join; a NATURAL CROSS JOIN keeps the form its warning names.
     */
    bool naturalJoinTakesAlias(const CodeGeneratorContext& context,
                               const std::vector<FromClauseItem>& fromClause,
                               size_t joinIndex) {
        const FromClauseItem& item = fromClause.at(joinIndex);
        const FromTableClause& table = item.table;
        if (item.leadingJoin != JoinKind::naturalInnerJoin || item.leadingJoinWrittenWithCross || !table.alias ||
            table.derivedSelect || !table.tableFunctionArgs.empty() ||
            context.activeCteTypedefByTableKey.contains(normalizeSqlIdentifier(table.tableName)) ||
            !context.fromSourceAlias(table)) {
            return false;
        }
        const auto& readPastPlainTable = context.naturalJoinAliasesReadPastPlainTable;
        return (enclosingQueryReadsTablePlain(context, context.fromSourceAlias(table)->baseStructName) ||
                std::find(readPastPlainTable.begin(), readPastPlainTable.end(), normalizeSqlIdentifier(*table.alias)) !=
                    readPastPlainTable.end()) &&
               naturalJoinColumnNames(context, fromClause, joinIndex).has_value();
    }

    /**
     *  The aliases, as SQLite keys them, of the NATURAL joined sources of `selectNode` a subquery
     *  reads past a FROM of its own that reads the table plain. Written as the plain table, such a
     *  source and the subquery's would be one: `FROM c NATURAL JOIN w AS v WHERE EXISTS (SELECT 1
     *  FROM w WHERE w.y <> v.y)` came out as `WHERE "w"."y" <> "w"."y"`, false of every row (card
     *  780), so `naturalJoinTakesAlias` writes it with its alias.
     */
    std::vector<std::string> naturalJoinAliasesReadPastPlainTable(const SelectNode& selectNode) {
        std::vector<std::string> aliases;
        for (const FromClauseItem& item: selectNode.fromClause) {
            if (item.leadingJoin == JoinKind::naturalInnerJoin && item.table.alias && !item.table.derivedSelect &&
                subqueryReadsAliasPastPlainTable(selectNode, *item.table.alias, item.table.tableName)) {
                aliases.push_back(normalizeSqlIdentifier(*item.table.alias));
            }
        }
        return aliases;
    }

    /**
     *  The CTE a `count(*)` of a select counts where its FROM is led by that CTE and the first
     *  table after it is read through an alias alone. `count<T>()` of that table names a source
     *  no FROM item reads plainly: `FROM c JOIN w AS v ON …` came out as `select(count<W>(),
     *  join<alias_a<W>>(on(…)))`, which sqlite_orm runs over a FROM of `"w"` with `c` nowhere —
     *  `SQL logic error` (card 780). `count<cte_0>()` names the source the FROM is led by; a SQL
     *  alias of the CTE that no `alias_a<cte_0>` carries leaves it read as that CTE all the same.
     */
    std::optional<std::string> countedLeadingCteSource(const CodeGeneratorContext& context,
                                                       const std::vector<FromClauseItem>& fromClause,
                                                       const SelectFromSources& sources) {
        if (fromClause.empty() || fromClause.front().table.derivedSelect ||
            context.fromSourceAlias(fromClause.front().table) ||
            !sources.aliasBaseStructs.contains(context.structName)) {
            return std::nullopt;
        }
        const auto cteIt =
            context.activeCteTypedefByTableKey.find(normalizeSqlIdentifier(fromClause.front().table.tableName));
        if (cteIt == context.activeCteTypedefByTableKey.end()) {
            return std::nullopt;
        }
        return cteIt->second;
    }

    /**
     *  The join actually written for a FROM item that is a join clause of its own. A comma or a
     *  CROSS JOIN bringing in an aliased source cannot go through `cross_join<alias_b<T>>()`:
     *  sqlite_orm serializes that as a plain `CROSS JOIN "t"`, and every `alias_column<alias_b<T>>`
     *  naming the source then names one the statement does not have — `SQL logic error`. Only a
     *  join carrying a constraint writes the alias out, so such an item becomes
     *  `join<alias_b<T>>(on(true))`: `JOIN "t" "b" ON 1` answers the rows of the cartesian product,
     *  and, like the comma it stands for, raises no reordering barrier.
     */
    JoinKind emittedJoinKind(const CodeGeneratorContext& context,
                             const std::vector<FromClauseItem>& fromClause,
                             size_t joinIndex) {
        const FromClauseItem& item = fromClause.at(joinIndex);
        const JoinKind joinKind = generatedJoinKind(item);
        if (joinKind == JoinKind::crossJoin && item.table.alias && context.fromSourceAlias(item.table)) {
            return JoinKind::joinPlain;
        }
        if (joinKind == JoinKind::naturalInnerJoin && naturalJoinTakesAlias(context, fromClause, joinIndex)) {
            return JoinKind::joinPlain;
        }
        return joinKind;
    }

    /**
     *  Whether `fromClause` reads `tableName` as a source written without an alias. Such a source
     *  is the one the bare table name qualifies — `FROM t AS x JOIN t ON x.id = t.id` reads the
     *  table twice, and `t.id` is the column of the second source, not of `x` — so the name is
     *  not handed to an aliased source of the same table.
     */
    bool fromClauseHasUnaliasedSource(const std::vector<FromClauseItem>& fromClause, std::string_view tableName) {
        const auto tableKey = normalizeSqlIdentifier(tableName);
        return std::any_of(fromClause.begin(), fromClause.end(), [&](const FromClauseItem& item) {
            return !item.table.alias && normalizeSqlIdentifier(item.table.tableName) == tableKey;
        });
    }

    /**
     *  Whether the aliased `source` of `fromClause` is a CTE the FROM reads more than once. Such
     *  a source is read through an alias of its own, `alias_a<cte_0>`, which sqlite_orm writes as
     *  `"1" "a"`: written as the plain CTE, `FROM c AS x JOIN c AS y ON x.nm = y.nm` would compare
     *  a row with itself. A CTE the FROM reads once keeps its plain typedef, all its columns need.
     */
    bool cteSourceTakesAlias(const CodeGeneratorContext& context,
                             const std::vector<FromClauseItem>& fromClause,
                             const FromTableClause& source) {
        const auto cteKey = normalizeSqlIdentifier(source.tableName);
        if (!source.alias || source.derivedSelect || !source.tableFunctionArgs.empty() ||
            context.activeCteTypedefByTableKey.find(cteKey) == context.activeCteTypedefByTableKey.end()) {
            return false;
        }
        return std::count_if(fromClause.begin(), fromClause.end(), [&](const FromClauseItem& item) {
                   return !item.table.derivedSelect && item.table.tableFunctionArgs.empty() &&
                          normalizeSqlIdentifier(item.table.tableName) == cteKey;
               }) > 1;
    }

    /**
     *  Whether the join generated for `item` gives up the reordering barrier the SQL asked
     *  for. A comma and a written `CROSS JOIN` both parse as `crossJoin` and answer the same
     *  rows, but only the keyword keeps SQLite from reordering the tables: measured on 3.51.0
     *  with EXPLAIN QUERY PLAN, `FROM big, small ON big.x = small.y` searches the indexed
     *  table exactly as `JOIN` does, while `CROSS JOIN` scans both in the order written. So
     *  `join<T>(...)` is an exact translation of the comma form and there is nothing to warn
     *  about, while the keyword form loses the barrier along the way.
     */
    bool generatedJoinLosesCrossJoinBarrier(const FromClauseItem& item) {
        return item.leadingJoin == JoinKind::crossJoin && !item.leadingJoinWrittenAsComma &&
               generatedJoinKind(item) != JoinKind::crossJoin;
    }

    /**
     *  Whether the join written for `item` gives up the barrier of a written `CROSS JOIN` for
     *  the alias of its source: `join<alias_b<T>>(on(true))` answers the rows, the barrier has
     *  no form that keeps the alias. A comma raised none, so it loses nothing.
     */
    bool aliasedCrossJoinLosesBarrier(const CodeGeneratorContext& context,
                                      const std::vector<FromClauseItem>& fromClause,
                                      size_t joinIndex) {
        const FromClauseItem& item = fromClause.at(joinIndex);
        return item.leadingJoin == JoinKind::crossJoin && !item.leadingJoinWrittenAsComma &&
               generatedJoinKind(item) == JoinKind::crossJoin &&
               emittedJoinKind(context, fromClause, joinIndex) != JoinKind::crossJoin;
    }

    /**
     *  The warning a written CROSS JOIN carrying a constraint leaves behind, anchored on the
     *  condition the ON was written with. A USING names its columns with no node of its own,
     *  so there is no span to underline and the warning goes out with no anchor at all.
     */
    CodegenWarning constrainedCrossJoinWarning(const FromClauseItem& item, std::string_view generatedType) {
        std::string message = "CROSS JOIN carrying a constraint has no sqlite_orm form; generated join<" +
                              std::string(generatedType) +
                              ">(...) answers the same rows, but leaves SQLite free to reorder the join";
        if (item.onExpression) {
            return sourceSpanWarning(std::move(message), *item.onExpression);
        }
        return CodegenWarning{std::move(message)};
    }

    /**
     *  The warning a written `CROSS JOIN` of an aliased source leaves behind. The join carries no
     *  constraint, so there is no node to anchor at and the warning goes out unanchored.
     */
    CodegenWarning aliasedCrossJoinWarning(std::string_view generatedType) {
        return CodegenWarning{"CROSS JOIN of an aliased source has no sqlite_orm form that writes the alias; generated "
                              "join<" +
                              std::string(generatedType) +
                              ">(on(true)) answers the same rows, but leaves SQLite free to reorder the join"};
    }

    /**
     *  The warning a NATURAL CROSS JOIN leaves behind: `natural_join<T>()` answers its rows, but
     *  the CROSS that kept SQLite from reordering the tables has no sqlite_orm form. The join
     *  names its columns with no node of its own, so the warning goes out with no anchor.
     */
    CodegenWarning naturalCrossJoinWarning(std::string_view generatedType) {
        return CodegenWarning{"NATURAL CROSS JOIN has no sqlite_orm form; generated natural_join<" +
                              std::string(generatedType) +
                              ">() answers the same rows, but leaves SQLite free to reorder the join"};
    }

    /**
     *  How each item of `fromClause` is written out, indexed like it; the first item is the
     *  select's own source and is marked `inferred` unless the `from<...>()` stands for it.
     *  `sourcesNamedByFromClause` is how many leading items that clause stands for. The join
     *  loops of both generators write their clauses from this, and whatever has to know how
     *  a source reaches sqlite_orm reads it from here too.
     */
    std::vector<FromItemEmission> fromItemEmissions(const CodeGeneratorContext& context,
                                                    const std::vector<FromClauseItem>& fromClause,
                                                    size_t sourcesNamedByFromClause) {
        auto isCteSource = [&](std::string_view tableName) -> bool {
            auto key = normalizeSqlIdentifier(tableName);
            return context.activeCteTypedefByTableKey.find(key) != context.activeCteTypedefByTableKey.end();
        };
        std::vector<FromItemEmission> emissions;
        emissions.reserve(fromClause.size());
        if (fromClause.empty()) {
            return emissions;
        }
        emissions.push_back(sourcesNamedByFromClause > 0u ? FromItemEmission::namedByFromClause
                                                          : FromItemEmission::inferred);
        const bool firstFromIsCte = isCteSource(fromClause.at(0).table.tableName);
        bool emittedNonCteJoin = false;
        for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
            const auto& joinItem = fromClause.at(joinIndex);
            const JoinKind joinKind = generatedJoinKind(joinItem);
            if (joinIndex < sourcesNamedByFromClause) {
                emissions.push_back(FromItemEmission::namedByFromClause);
            } else if (isCteSource(joinItem.table.tableName) && joinKind == JoinKind::crossJoin) {
                emissions.push_back(FromItemEmission::inferred);
            } else if (firstFromIsCte && !emittedNonCteJoin && joinKind == JoinKind::crossJoin) {
                emittedNonCteJoin = true;
                emissions.push_back(FromItemEmission::inferred);
            } else {
                emittedNonCteJoin = true;
                emissions.push_back(FromItemEmission::joinClause);
            }
        }
        return emissions;
    }

    /**
     *  The FROM sources of `fromClause` as the select generators spell them: the same alias,
     *  CTE and struct resolution their clause loops use, and the same rule for which items
     *  become a `join<T>(...)` clause and which are left for sqlite_orm to infer. Where
     *  `starReadsPlainStruct`, the leading source is the plain struct the star reads, however the
     *  SQL aliased it: that is the recordset `get_all<T>()` and `asterisk<T>()` put in the FROM.
     */
    SelectFromSources selectFromSources(CodeGeneratorContext& context,
                                        const std::vector<FromClauseItem>& fromClause,
                                        bool starReadsPlainStruct) {
        SelectFromSources sources;
        auto isCteSource = [&](std::string_view tableName) -> bool {
            auto key = normalizeSqlIdentifier(tableName);
            return context.activeCteTypedefByTableKey.find(key) != context.activeCteTypedefByTableKey.end();
        };
        auto recordsetType = [&](const FromTableClause& table) -> std::string {
            const bool readPlain = starReadsPlainStruct && &table == &fromClause.front().table;
            if (!readPlain) {
                if (table.alias) {
                    if (const TableAliasInfo* alias = context.fromSourceAlias(table)) {
                        return alias->ormAliasType;
                    }
                } else if (auto aliasIt = context.activeTableAliases.find(table.tableName);
                           aliasIt != context.activeTableAliases.end()) {
                    return aliasIt->second.ormAliasType;
                }
            }
            auto key = normalizeSqlIdentifier(table.tableName);
            if (auto cteIt = context.activeCteTypedefByTableKey.find(key);
                cteIt != context.activeCteTypedefByTableKey.end()) {
                return cteIt->second;
            }
            return context.structNameForTable(table.tableName);
        };
        auto addImplicitSource = [&](const FromTableClause& table) {
            if (isCteSource(table.tableName)) {
                sources.hasCteSource = true;
            }
            sources.implicitTypes.push_back(recordsetType(table));
        };
        bool inLeadingRun = true;
        for (size_t index = 0; index < fromClause.size(); ++index) {
            const auto& item = fromClause.at(index);
            if (index > 0 && generatedJoinKind(item) != JoinKind::crossJoin) {
                inLeadingRun = false;
            }
            if (inLeadingRun) {
                sources.leadingTypes.push_back(recordsetType(item.table));
                if (item.table.alias && !(starReadsPlainStruct && index == 0) && context.fromSourceAlias(item.table)) {
                    sources.leadingAnyAliased = true;
                }
            }
            sources.allTypes.push_back(recordsetType(item.table));
            sources.covered.insert(sources.allTypes.back());
            if (!isCteSource(item.table.tableName)) {
                std::string structName = context.structNameForTable(item.table.tableName);
                const JoinKind emitted = index > 0 ? emittedJoinKind(context, fromClause, index) : JoinKind::crossJoin;
                if (emitted == JoinKind::naturalInnerJoin || emitted == JoinKind::naturalLeftJoin) {
                    // `natural_join<alias_b<T>>()` writes the plain table, and the columns of its
                    // source name it: `SELECT v.y FROM u NATURAL JOIN w AS v` is `&W::y` over a
                    // `from<U>()` the inferred FROM would drop (card 773).
                    sources.covered.insert(std::move(structName));
                } else if (structName != sources.allTypes.back()) {
                    sources.aliasBaseStructs.insert(std::move(structName));
                }
            }
        }
        // A struct some source of the clause reads plainly is named by that clause, aliased
        // sources of the same table beside it or not: in `FROM users a JOIN users ON …` the
        // `&Users::id` of the join is the joined row's, and pinning the FROM keeps it so.
        for (const auto& type: sources.covered) {
            sources.aliasBaseStructs.erase(type);
        }
        if (fromClause.empty()) {
            return sources;
        }
        addImplicitSource(fromClause.at(0).table);
        const auto emissions = fromItemEmissions(context, fromClause, 0u);
        for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
            if (emissions.at(joinIndex) == FromItemEmission::inferred) {
                addImplicitSource(fromClause.at(joinIndex).table);
            }
        }
        return sources;
    }

    /**
     *  The alias type a bare `*` has to read its leading source through, or nothing where the plain
     *  struct does. `get_all<T>()` and `asterisk<T>()` write the leading source as a plain `"t"`,
     *  which is all an aliased one needs as long as nothing else in the FROM answers to that name:
     *  its qualified columns are then the plain table's (`FROM users a JOIN users b ON a.id = b.id`
     *  runs as `FROM "users" JOIN "users" "b" ON "users"."id" = "b"."id"`). Where the FROM also
     *  reads the table unaliased, the name is taken — `FROM "users" JOIN "users"` is ambiguous to
     *  SQLite — and the star reads the alias, `asterisk<alias_a<T>>()`. So it does where a subquery
     *  reads the alias past a FROM of its own that reads the table plain: in `FROM users a WHERE
     *  EXISTS (SELECT 1 FROM users WHERE users.id = a.id + 1)` the plain `"users"."id"` would be
     *  the inner row's, so the source is settled before a single subquery is generated. A copy of
     *  the type rather than the `TableAliasInfo`: generating a subquery swaps the alias maps of the
     *  context, and a pointer into them is left dangling.
     */
    std::optional<std::string> starLeadingSourceAlias(const CodeGeneratorContext& context,
                                                      const SelectNode& selectNode) {
        if (!starReadsLeadingSourceAlias(selectNode)) {
            return std::nullopt;
        }
        if (const TableAliasInfo* alias = context.fromSourceAlias(selectNode.fromClause.front().table)) {
            return alias->ormAliasType;
        }
        return std::nullopt;
    }

    /**
     *  Whether a bare `*` of `selectNode` reads its leading source through the alias, as
     *  `starLeadingSourceAlias` tells.
     */
    bool starReadsLeadingSourceAlias(const SelectNode& selectNode) {
        const auto& fromClause = selectNode.fromClause;
        if (fromClause.empty()) {
            return false;
        }
        const auto& leading = fromClause.front().table;
        return leading.alias && (fromClauseHasUnaliasedSource(fromClause, leading.tableName) ||
                                 subqueryReadsAliasPastPlainTable(selectNode, *leading.alias, leading.tableName));
    }

    namespace {
        /**
         *  The columns the batch declares for table `source`, each a reference qualified by
         *  `qualifier` and spanning `star`, or the whole `selectNode` where no star of its own
         *  names them; nothing where they are unknown — a CTE, a subquery, a table-valued function
         *  or a table the batch does not create.
         */
        std::optional<std::vector<SelectColumn>> qualifiedSourceColumns(const CodeGeneratorContext& context,
                                                                        const SelectNode& selectNode,
                                                                        const FromTableClause& source,
                                                                        std::string_view qualifier,
                                                                        const AstNode* star) {
            const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
            if (source.derivedSelect || !source.tableFunctionArgs.empty() ||
                context.activeCteTypedefByTableKey.contains(sourceKey)) {
                return std::nullopt;
            }
            const auto tableIterator = context.sourceTableColumnsByNormalizedName.find(sourceKey);
            if (tableIterator == context.sourceTableColumnsByNormalizedName.end()) {
                return std::nullopt;
            }
            std::vector<SelectColumn> columns;
            for (const SourceTableColumn& column: tableIterator->second) {
                auto reference = std::make_shared<QualifiedColumnRefNode>(qualifier,
                                                                          column.sqlName,
                                                                          star ? star->location : selectNode.location);
                reference->sourceSpan = star ? star->sourceSpan : selectNode.sourceSpan;
                columns.push_back(SelectColumn{std::move(reference), ""});
            }
            return columns;
        }

        /**
         *  The columns of CTE `source` the batch names every one of, each a reference qualified by
         *  `qualifier` and spanning `spanNode`; nothing where it does not name them all.
         */
        std::optional<std::vector<SelectColumn>> cteSourceColumns(const CodeGeneratorContext& context,
                                                                  const FromTableClause& source,
                                                                  std::string_view qualifier,
                                                                  const AstNode& spanNode) {
            const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
            if (!context.cteKeysNamingEveryColumn.contains(sourceKey)) {
                return std::nullopt;
            }
            const auto listIterator = context.cteColumnNamesByTableKey.find(sourceKey);
            const std::vector<std::string>& names = listIterator != context.cteColumnNamesByTableKey.end()
                                                        ? listIterator->second
                                                        : context.cteResultColumnNamesByTableKey.at(sourceKey);
            std::vector<SelectColumn> columns;
            for (const std::string& name: names) {
                auto reference = std::make_shared<QualifiedColumnRefNode>(qualifier, name, spanNode.location);
                reference->sourceSpan = spanNode.sourceSpan;
                columns.push_back(SelectColumn{std::move(reference), ""});
            }
            return columns;
        }

        /**
         *  Whether CTE `source` reads a column off the right side of a LEFT JOIN that the schema
         *  declares NOT NULL (`CodeGeneratorContext::nullExtendedCteColumns`).
         */
        bool cteReadsNullExtendedRow(const CodeGeneratorContext& context, const FromTableClause& source) {
            const std::string prefix = normalizeSqlIdentifier(source.tableName) + "|";
            const auto iterator = context.nullExtendedCteColumns.lower_bound(prefix);
            return iterator != context.nullExtendedCteColumns.end() && iterator->first.starts_with(prefix);
        }

        /**
         *  Whether a select reads a column of CTE `source` back wider than the column its driving
         *  SELECT names (`CodeGeneratorContext::cteColumnReadBackCppTypes`).
         */
        bool cteReadsBackWidenedColumn(const CodeGeneratorContext& context, const FromTableClause& source) {
            const std::string prefix = normalizeSqlIdentifier(source.tableName) + "|";
            const auto iterator = context.cteColumnReadBackCppTypes.lower_bound(prefix);
            return iterator != context.cteColumnReadBackCppTypes.end() && iterator->first.starts_with(prefix);
        }

        /**
         *  Whether CTE `source` reads a column straight off a column the schema declares NOT NULL
         *  (`CodeGeneratorContext::cteColumnFields`), which a LEFT JOIN bringing the CTE in leaves
         *  NULL in a row with no match.
         */
        bool cteReadsNotNullColumn(const CodeGeneratorContext& context, const FromTableClause& source) {
            const std::string prefix = normalizeSqlIdentifier(source.tableName) + "|";
            for (auto iterator = context.cteColumnFields.lower_bound(prefix);
                 iterator != context.cteColumnFields.end() && iterator->first.starts_with(prefix);
                 ++iterator) {
                if (!iterator->second.nullable) {
                    return true;
                }
            }
            return false;
        }

        /**
         *  The columns a star over FROM item `item` reads, where a row may come back NULL in a
         *  column the schema declares NOT NULL: a table or a CTE a LEFT JOIN brings in, or a CTE
         *  that reads such a column. `asterisk<U>()` and `asterisk<cte_0>()` read the row into the fields of
         *  the struct, so `SELECT u.* FROM t LEFT JOIN u ON u.id = t.a` read a row with no match
         *  as `NULL, 0, ""` where SQLite answers `NULL, NULL, NULL` (card 715). So is a star over a
         *  CTE with a column read back wider than the member naming it, which `asterisk<cte_0>()`
         *  read narrowed: `id AS v UNION ALL SELECT 2.5` read the 2.5 as 2 (card 771). Each column,
         *  written `u.col`, is widened the way an explicit list of them is. `star` is the `u.*`
         *  the columns span, or the whole `selectNode` for a bare `*`. Nothing for any other
         *  source, or where the batch does not declare the columns.
         */
        std::optional<std::vector<SelectColumn>> nullExtendedStarColumns(const CodeGeneratorContext& context,
                                                                         const SelectNode& selectNode,
                                                                         const FromClauseItem& item,
                                                                         const QualifiedAsteriskNode* star) {
            const FromTableClause& source = item.table;
            if (source.derivedSelect || !source.tableFunctionArgs.empty()) {
                return std::nullopt;
            }
            const std::string qualifier = star ? star->tableName : source.alias ? *source.alias : source.tableName;
            const AstNode& spanNode = star ? static_cast<const AstNode&>(*star) : selectNode;
            const bool nullExtended = item.leadingJoin == JoinKind::leftJoin ||
                                      item.leadingJoin == JoinKind::leftOuterJoin ||
                                      item.leadingJoin == JoinKind::naturalLeftJoin;
            if (context.activeCteTypedefByTableKey.contains(normalizeSqlIdentifier(source.tableName))) {
                return (nullExtended && cteReadsNotNullColumn(context, source)) ||
                               cteReadsNullExtendedRow(context, source) || cteReadsBackWidenedColumn(context, source)
                           ? cteSourceColumns(context, source, qualifier, spanNode)
                           : std::nullopt;
            }
            return nullExtended ? qualifiedSourceColumns(context, selectNode, source, qualifier, star) : std::nullopt;
        }

        /**
         *  Whether `source` is a CTE the batch declares before the one whose body is generated, as
         *  `c` of `d AS (SELECT * FROM c)`; a recursive CTE reading itself is not.
         */
        bool readsEarlierCte(const CodeGeneratorContext& context, const FromTableClause& source) {
            const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
            return !source.derivedSelect && source.tableFunctionArgs.empty() && sourceKey != context.anchorCteKey &&
                   context.activeCteTypedefByTableKey.contains(sourceKey);
        }

        /**
         *  The columns a bare `*` of `selectNode` reads: every source of the FROM by its alias or
         *  else by its name, the way SQLite expands it, a CTE by the columns the batch names it
         *  (`FROM c JOIN orders …` read `c.id, c.name, orders.id, …` where `asterisk<Orders>()`
         *  read the columns of `orders` alone, card 726). A source joined `USING (…)` leaves out the
         *  columns it names, and a NATURAL one the columns it shares with the sources before it.
         *  Nothing where the batch does not declare the columns of a source.
         */
        std::optional<std::vector<SelectColumn>> bareStarColumns(const CodeGeneratorContext& context,
                                                                 const SelectNode& selectNode) {
            std::vector<SelectColumn> columns;
            // The columns of the sources before the current one, by name, for a NATURAL join to match.
            std::unordered_set<std::string> leftColumnKeys;
            for (const FromClauseItem& item: selectNode.fromClause) {
                const FromTableClause& source = item.table;
                const std::string qualifier = source.alias ? *source.alias : source.tableName;
                auto sourceColumns =
                    !source.derivedSelect && source.tableFunctionArgs.empty() &&
                            context.activeCteTypedefByTableKey.contains(normalizeSqlIdentifier(source.tableName))
                        ? cteSourceColumns(context, source, qualifier, selectNode)
                        : qualifiedSourceColumns(context, selectNode, source, qualifier, nullptr);
                if (!sourceColumns) {
                    return std::nullopt;
                }
                std::unordered_set<std::string> mergedColumnKeys;
                if (item.leadingJoin == JoinKind::naturalInnerJoin || item.leadingJoin == JoinKind::naturalLeftJoin) {
                    mergedColumnKeys = leftColumnKeys;
                }
                for (const std::string& name: item.usingColumnNames) {
                    mergedColumnKeys.insert(normalizeSqlIdentifier(name));
                }
                for (SelectColumn& column: *sourceColumns) {
                    const auto& reference = static_cast<const QualifiedColumnRefNode&>(*column.expression);
                    std::string columnKey = normalizeSqlIdentifier(reference.columnName);
                    if (mergedColumnKeys.contains(columnKey)) {
                        continue;
                    }
                    leftColumnKeys.insert(std::move(columnKey));
                    columns.push_back(std::move(column));
                }
            }
            return columns;
        }
    }  // namespace

    /**
     *  The result columns the driving SELECT of a CTE is generated from. A star that reads a table
     *  through an alias would be `asterisk<alias_a<T>>()`, which sqlite_orm does not compile inside
     *  a CTE: it reads the columns of a CTE back with `extract_colref_expressions`, whose
     *  `asterisk_t` overload looks the table up with `pick_table`, and an alias is no table. Such
     *  a star — `x.*` of an aliased table, or a bare `*` whose leading source is read through its
     *  alias — stands for the columns it reads, each written `x.col`, the form an explicit list
     *  of them already has: `alias_column<alias_a<T>>(&T::col)`. A bare `*` stands for every
     *  source of the FROM, each by its alias or else by its name, the way SQLite expands it: a
     *  source joined `USING (…)` leaves out the columns it names, and a NATURAL one the columns
     *  it shares with the sources before it, so `FROM users AS x JOIN users USING (id)` reads
     *  `x.id, x.name, x.nick, users.name, users.nick` (measured on 3.51.0). A bare `*` over a join
     *  is spelled out the same way with no alias in sight: `asterisk<T>()` stands for the leading
     *  source alone, and `FROM users LEFT JOIN orders USING (name)` would give the CTE the columns
     *  of `users` and none of `orders`. The star stays where the batch does not declare the columns
     *  of a source it reads, or reads one that is no table — a CTE, a subquery, a table-valued
     *  function — and `warnings` says why its code does not compile or what it leaves out. A star
     *  over an earlier CTE, `*` or `y.*` of `FROM c AS y`, stands for the columns the batch names
     *  `c`: `asterisk<cte_0>()` gives the CTE no column a select reading it can name, and
     *  `column<cte_1>("id")` does not compile (card 764). Where the batch does not name every
     *  column of `c` it is `asterisk<cte_0>()` alone, and beside other result columns, or read
     *  through the alias of a CTE the FROM reads under several names, it stays with a warning.
     *  A `t.*` of a table read by its name is `asterisk<T>()` only where it is the one result
     *  column and `t` the leading source; elsewhere it stands for the columns of `t`, so `SELECT
     *  users.*, orders.* FROM users JOIN orders …` reads seven columns, not two (card 660).
     */
    std::vector<SelectColumn> cteBodyResultColumns(const CodeGeneratorContext& context,
                                                   const SelectNode& selectNode,
                                                   std::vector<CodegenWarning>& warnings) {
        auto starWarning = [](std::string_view star, const AstNode& node) {
            return sourceSpanWarning("`" + std::string(star) +
                                         "` in a CTE reads a table through its alias, and the batch does not declare "
                                         "the columns of every source it reads: sqlite_orm does not compile "
                                         "asterisk<alias_a<T>>() in a CTE (it looks the columns up with pick_table, "
                                         "and an alias is no table), so the columns have to be spelled out",
                                     node);
        };

        auto joinStarWarning = [](const AstNode& node) {
            return sourceSpanWarning("`*` over a join in a CTE reads a source whose columns the batch does not "
                                     "declare: asterisk<T>() stands for the leading source alone, so the CTE "
                                     "leaves out the columns of the sources joined to it",
                                     node);
        };

        const bool isStar = selectNode.columns.size() == 1u && !selectNode.columns.front().expression;
        if (isStar) {
            const bool readsAlias = starReadsLeadingSourceAlias(selectNode);
            if (!readsAlias && selectNode.fromClause.size() == 1u) {
                if (auto columns =
                        nullExtendedStarColumns(context, selectNode, selectNode.fromClause.front(), nullptr)) {
                    return std::move(*columns);
                }
                if (readsEarlierCte(context, selectNode.fromClause.front().table)) {
                    if (auto columns = bareStarColumns(context, selectNode)) {
                        return std::move(*columns);
                    }
                }
            }
            if (!readsAlias && selectNode.fromClause.size() < 2u) {
                return selectNode.columns;
            }
            if (auto columns = bareStarColumns(context, selectNode)) {
                return std::move(*columns);
            }
            warnings.push_back(readsAlias ? starWarning("*", selectNode) : joinStarWarning(selectNode));
            return selectNode.columns;
        }
        std::vector<SelectColumn> columns;
        for (const SelectColumn& column: selectNode.columns) {
            const auto* star = dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
            const FromTableClause* aliasedSource = nullptr;
            const FromTableClause* cteSource = nullptr;
            const FromTableClause* tableSource = nullptr;
            if (star && !star->schemaName) {
                for (const FromClauseItem& item: selectNode.fromClause) {
                    const bool namedByStar =
                        normalizeSqlIdentifier(item.table.alias ? *item.table.alias : item.table.tableName) ==
                        normalizeSqlIdentifier(star->tableName);
                    if (!namedByStar || item.table.derivedSelect || !item.table.tableFunctionArgs.empty()) {
                        continue;
                    }
                    if (context.activeCteTypedefByTableKey.contains(normalizeSqlIdentifier(item.table.tableName))) {
                        cteSource = &item.table;
                    } else if (item.table.alias) {
                        aliasedSource = &item.table;
                    } else {
                        tableSource = &item.table;
                    }
                    break;
                }
            }
            // `y.*` of `FROM c AS y` stands for the columns of `c`, each written `y.col`:
            // `asterisk<cte_0>()` names no column of the CTE a select reading it can name, and
            // beside other result columns, or through the alias a CTE read under several names
            // takes, it counts as one column or does not compile. Where the batch does not name the
            // columns of `c`, `asterisk<cte_0>()` alone is read as the whole result of the select.
            if (cteSource) {
                const TableAliasInfo* alias = context.fromSourceAlias(*cteSource);
                const bool readThroughAlias = alias && !context.isWrittenWithoutAlias(*alias);
                auto sourceColumns = readsEarlierCte(context, *cteSource)
                                         ? cteSourceColumns(context, *cteSource, star->tableName, *star)
                                         : std::nullopt;
                if (!sourceColumns && selectNode.columns.size() == 1u && !readThroughAlias &&
                    !cteReadsNullExtendedRow(context, *cteSource)) {
                    columns.push_back(column);
                    continue;
                }
                if (!sourceColumns) {
                    sourceColumns = cteSourceColumns(context, *cteSource, star->tableName, *star);
                }
                if (!sourceColumns) {
                    warnings.push_back(sourceSpanWarning(
                        "`" + star->tableName +
                            ".*` in a CTE reads a CTE whose columns the batch does not name: sqlite_orm counts "
                            "asterisk<cte>() beside other result columns as one column and does not compile "
                            "asterisk<alias_a<cte>>() in a CTE, so the columns have to be spelled out",
                        *star));
                    columns.push_back(column);
                    continue;
                }
                columns.insert(columns.end(),
                               std::make_move_iterator(sourceColumns->begin()),
                               std::make_move_iterator(sourceColumns->end()));
                continue;
            }
            // `t.*` of a table read by its name is `asterisk<T>()`, which sqlite_orm reads the
            // columns of the CTE off as its whole result only where it is the one result column;
            // beside other columns it counts as one column, and the CTE indexes past the tuple it
            // gave. Nor does the CTE name its columns by `T` where `t` is not the leading source:
            // `column<cte_0>(&Users::oid)` for an `orders.*` over `FROM users JOIN orders`. So the
            // star stands for the columns of `t` there, each written `t.col`.
            if (tableSource) {
                if (selectNode.columns.size() == 1u && tableSource == &selectNode.fromClause.front().table) {
                    columns.push_back(column);
                    continue;
                }
                auto sourceColumns = qualifiedSourceColumns(context, selectNode, *tableSource, star->tableName, star);
                if (!sourceColumns) {
                    warnings.push_back(sourceSpanWarning(
                        "`" + star->tableName +
                            ".*` in a CTE reads a table whose columns the batch does not declare: sqlite_orm counts "
                            "asterisk<T>() beside other result columns as one column, and names the columns of a "
                            "CTE by its leading source, so the columns have to be spelled out",
                        *star));
                    columns.push_back(column);
                    continue;
                }
                columns.insert(columns.end(),
                               std::make_move_iterator(sourceColumns->begin()),
                               std::make_move_iterator(sourceColumns->end()));
                continue;
            }
            if (!aliasedSource) {
                columns.push_back(column);
                continue;
            }
            auto sourceColumns = qualifiedSourceColumns(context, selectNode, *aliasedSource, star->tableName, star);
            if (!sourceColumns) {
                warnings.push_back(starWarning(star->tableName + ".*", *star));
                columns.push_back(column);
                continue;
            }
            columns.insert(columns.end(),
                           std::make_move_iterator(sourceColumns->begin()),
                           std::make_move_iterator(sourceColumns->end()));
        }
        return columns;
    }

    /**
     *  The result columns a SELECT that drives no CTE is generated from. A bare `*` over a join
     *  answers the columns of every source, side by side, where `get_all<T>()` and `asterisk<T>()`
     *  read the leading source alone: `FROM users JOIN orders ON orders.uid = users.id` gave
     *  SQLite's five columns as the two of `users` with no word said (card 663), and a self-join
     *  — `FROM users x JOIN users z ON z.id = x.id + 1` — also lost the alias of its leading
     *  source (card 658). Such a star stands for the columns of every source, each written
     *  `x.col` or `t.col`, the form an explicit list of them has, so a self-join keeps both of its
     *  aliases. A star — `u.*`, or a bare `*` over one source — over a source whose NOT NULL
     *  columns may read NULL is spelled out the same way and widened column by column (see
     *  `nullExtendedStarColumns`). A star over a source whose columns the batch does not declare
     *  — a table it does not create, a CTE that does not name every column, a subquery, a
     *  table-valued function — stays, and `warnings` says it reads one source alone: not always
     *  the leading one, `FROM c JOIN orders …` over such a CTE reads `asterisk<Orders>()` (card
     *  726). A CTE that names every column is spelled out by them. Every other select keeps the
     *  result columns written.
     */
    std::vector<SelectColumn> selectResultColumns(const CodeGeneratorContext& context,
                                                  const SelectNode& selectNode,
                                                  std::vector<CodegenWarning>& warnings) {
        const bool isStar = selectNode.columns.size() == 1u && !selectNode.columns.front().expression;
        if (isStar && selectNode.fromClause.size() == 1u) {
            if (auto columns = nullExtendedStarColumns(context, selectNode, selectNode.fromClause.front(), nullptr)) {
                return std::move(*columns);
            }
            return selectNode.columns;
        }
        if (!isStar) {
            std::vector<SelectColumn> columns;
            for (const SelectColumn& column: selectNode.columns) {
                const auto* star = dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
                const FromClauseItem* source = nullptr;
                if (star && !star->schemaName) {
                    const std::string starKey = normalizeSqlIdentifier(star->tableName);
                    for (const FromClauseItem& item: selectNode.fromClause) {
                        if (normalizeSqlIdentifier(item.table.alias ? *item.table.alias : item.table.tableName) ==
                            starKey) {
                            source = &item;
                            break;
                        }
                    }
                }
                auto sourceColumns =
                    source ? nullExtendedStarColumns(context, selectNode, *source, star) : std::nullopt;
                if (!sourceColumns) {
                    columns.push_back(column);
                    continue;
                }
                columns.insert(columns.end(),
                               std::make_move_iterator(sourceColumns->begin()),
                               std::make_move_iterator(sourceColumns->end()));
            }
            return columns;
        }
        if (selectNode.fromClause.size() < 2u) {
            return selectNode.columns;
        }
        if (auto columns = bareStarColumns(context, selectNode)) {
            return std::move(*columns);
        }
        warnings.push_back(
            sourceSpanWarning("`*` over a join reads a source whose columns the batch does not declare: "
                              "get_all<T>() and asterisk<T>() stand for one source alone, so the rows leave out the "
                              "columns of the other sources",
                              selectNode));
        return selectNode.columns;
    }

    /**
     *  The result columns of `selectNode` with every star spelled out, the ones `selectResultColumns`
     *  leaves standing among them: a bare `*` over one source, `t.*` of a table or a CTE, each
     *  column written `x.col` as an explicit list of them is. A compound arm reads them so where
     *  another arm widens the column a star stands for: `asterisk<U>()` reads the row into the
     *  fields of the struct and takes no `as_optional(...)` of one column, so `u.* FROM t LEFT JOIN
     *  u UNION ALL * FROM u` read a row with no match as `NULL, 0, ""` (card 729). Nothing where a
     *  star reads a source whose columns the batch does not declare.
     */
    std::optional<std::vector<SelectColumn>> starSpelledOutResultColumns(const CodeGeneratorContext& context,
                                                                         const SelectNode& selectNode) {
        std::vector<CodegenWarning> ignoredWarnings;
        std::vector<SelectColumn> columns;
        for (SelectColumn& column: selectResultColumns(context, selectNode, ignoredWarnings)) {
            const auto* star = dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
            if (column.expression && !star) {
                columns.push_back(std::move(column));
                continue;
            }
            const FromClauseItem* source = nullptr;
            if (!star) {
                source = selectNode.fromClause.size() == 1u ? &selectNode.fromClause.front() : nullptr;
            } else if (!star->schemaName) {
                const std::string starKey = normalizeSqlIdentifier(star->tableName);
                for (const FromClauseItem& item: selectNode.fromClause) {
                    if (normalizeSqlIdentifier(item.table.alias ? *item.table.alias : item.table.tableName) ==
                        starKey) {
                        source = &item;
                        break;
                    }
                }
            }
            if (!source || source->table.derivedSelect || !source->table.tableFunctionArgs.empty()) {
                return std::nullopt;
            }
            const FromTableClause& table = source->table;
            const std::string qualifier = star ? star->tableName : table.alias ? *table.alias : table.tableName;
            const AstNode& spanNode = star ? static_cast<const AstNode&>(*star) : selectNode;
            auto sourceColumns = context.activeCteTypedefByTableKey.contains(normalizeSqlIdentifier(table.tableName))
                                     ? cteSourceColumns(context, table, qualifier, spanNode)
                                     : qualifiedSourceColumns(context, selectNode, table, qualifier, star);
            if (!sourceColumns) {
                return std::nullopt;
            }
            columns.insert(columns.end(),
                           std::make_move_iterator(sourceColumns->begin()),
                           std::make_move_iterator(sourceColumns->end()));
        }
        return columns;
    }

    /**
     *  The recordsets of `fromClause` that reach sqlite_orm with no alias written for them,
     *  however they are aliased in the SQL. A bare `*` that `starReadsPlainStruct` reads its
     *  leading source as the plain struct — `get_all<T>()` or `asterisk<T>()` — and
     *  `natural_join<alias_b<T>>()` serializes as a plain `NATURAL JOIN "t"` wherever in the FROM
     *  it stands; `from<alias_a<T>>()` and a constrained `join<alias_a<T>>(on(…))` — the aliased
     *  comma source included — write the alias out. Read off the same `emissions` and
     *  `emittedJoinKind` the join loop writes the clauses from, so the two cannot drift apart.
     */
    std::vector<std::string> sourcesWrittenWithoutAlias(const CodeGeneratorContext& context,
                                                        const std::vector<FromClauseItem>& fromClause,
                                                        const SelectFromSources& sources,
                                                        const std::vector<FromItemEmission>& emissions,
                                                        bool starReadsPlainStruct) {
        std::vector<std::string> types;
        if (starReadsPlainStruct && !fromClause.empty() && fromClause.front().table.alias) {
            if (const TableAliasInfo* alias = context.fromSourceAlias(fromClause.front().table)) {
                types.push_back(alias->ormAliasType);
            }
        }
        for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
            if (emissions.at(joinIndex) != FromItemEmission::joinClause) {
                continue;
            }
            switch (emittedJoinKind(context, fromClause, joinIndex)) {
                case JoinKind::crossJoin:
                case JoinKind::naturalInnerJoin:
                case JoinKind::naturalLeftJoin:
                    types.push_back(sources.allTypes.at(joinIndex));
                    break;
                default:
                    break;
            }
        }
        return types;
    }

    /** Whether `rowType` is one of the sources the FROM would name. */
    bool namesInferredSource(const SelectFromSources& sources, std::string_view rowType) {
        return std::find(sources.implicitTypes.begin(), sources.implicitTypes.end(), rowType) !=
               sources.implicitTypes.end();
    }

    namespace {

        /**
         *  Whether the FROM sqlite_orm infers would differ from the one the SQL asked for — wider,
         *  because the code names a recordset no source of this FROM clause stands for, or gone
         *  altogether, because the code of this select names none. A subquery in the WHERE names
         *  its own tables just as plainly as the outer ones, and that is what turns it into a
         *  cartesian product, so the widening half weighs `mentioned`, the mentions of this select
         *  and of every select nested in it alike.
         *
         *  The losing half weighs `ownVisibleMentions` instead: the mentions this select made
         *  itself, and of those the ones sqlite_orm can see. A mention that reached this level out
         *  of a nested scope is no FROM for this one to infer from — the subquery answers for it
         *  with a `from<...>()` of its own, and a `from<...>()` fixes the level it stands on and no
         *  other. With `SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users)` the two halves
         *  used to cancel out — the inherited mention of `Users` is one this FROM covers, so
         *  nothing looked wider, and nothing looked lost either — and the outer select went out
         *  with no table at all, answering one row where SQLite answers one per row of the table.
         *  A mention made under the field operand of a MATCH is the level's own and yet invisible
         *  to sqlite_orm, so it is out of this half too: `SELECT iif(a MATCH 'x', 1, 2) FROM users`
         *  hands the inferred FROM nothing, however plainly the code names the table.
         */
        bool implicitFromDiffers(const SelectFromSources& sources,
                                 const std::set<std::string>& mentioned,
                                 const std::set<std::string>& ownVisibleMentions) {
            // Code that names no recordset of its own leaves sqlite_orm nothing to infer a FROM
            // from, and the table is dropped rather than widened: `SELECT row_number() OVER () FROM
            // users` runs as `SELECT ROW_NUMBER() OVER ()` and answers with one row where SQLite
            // answers with one per row of the table. Naming the sources is what brings the table
            // back.
            if (ownVisibleMentions.empty()) {
                return true;
            }
            // The same goes for one source the code does not name while it names others: over
            // `SELECT uid FROM t, u` the code names `U` alone, the cross join takes `U` back out
            // of the tables sqlite_orm collected, and `t` is left with no FROM — `SQL logic error`.
            for (const auto& type: sources.implicitTypes) {
                if (ownVisibleMentions.find(type) == ownVisibleMentions.end()) {
                    return true;
                }
            }
            for (const auto& type: mentioned) {
                if (sources.covered.find(type) == sources.covered.end()) {
                    return true;
                }
            }
            return false;
        }

    }  // namespace

    namespace {

        /**
         *  Whether the clauses of this select name every recordset the code of this select names —
         *  the invariant a pinned FROM rests on. A base struct of an aliased source is the case
         *  that breaks it: where a column of an aliased table still comes out as `&T::x`, a
         *  `from<alias_a<T>>()` beside it leaves the SQL selecting from a table that column no
         *  longer belongs to — `no such column`, where the inferred FROM at least ran.
         *
         *  Only the mentions this level made itself are asked about. A subquery naming the same
         *  table plainly is the shape `SELECT name FROM users u WHERE id IN (SELECT id FROM
         *  users)`, and there the outer `from<alias_a<Users>>()` is exactly what is needed: the
         *  subquery answers for its own FROM, while leaving the outer one implicit collects both
         *  mentions into it and multiplies the rows.
         */
        bool clausesNameEveryMention(const SelectFromSources& sources, const std::set<std::string>& mentioned) {
            for (const auto& type: mentioned) {
                if (sources.aliasBaseStructs.find(type) != sources.aliasBaseStructs.end()) {
                    return false;
                }
            }
            return true;
        }

    }  // namespace

    /**
     *  Whether sqlite_orm would give a select that has no FROM clause one of its own. A
     *  `select(...)` with no `from<...>()` is serialized with a FROM of every recordset its code
     *  names, a nested select's included, and there is no spelling that leaves the FROM out
     *  once one is named. `SELECT (SELECT b) FROM t` reads `b` of the row the outer select is
     *  at; `select(&T::b)` runs as `(SELECT "t"."b" FROM "t")` and answers the first row of the
     *  table for every row. `SELECT (SELECT count(*) FROM u)` is the same at the top level:
     *  one row where the table has any, none where it has none.
     *
     *  Every mention sqlite_orm sees counts, a nested select's included, because it collects
     *  those into the FROM as well. Where no statement encloses this one, a column it names itself
     *  refers to nothing SQLite could resolve, and such a select is left to the FROM sqlite_orm
     *  infers as before: it is only when the code of this select names no table of its own that
     *  the mentions come from a query SQLite would run.
     */
    bool inferredFromWouldBeInvented(const SelectNode& selectNode, const CodeGeneratorContext& context) {
        if (!selectNode.fromClause.empty() || context.emittedTableTypes.empty()) {
            return false;
        }
        const bool enclosedByStatement = context.selectNestingLevel > 1u;
        return enclosedByStatement || context.ownVisibleEmittedTableTypes.empty();
    }

    namespace {

        /** The `from<...>()` naming `types`. */
        std::string explicitFromClause(const std::vector<std::string>& types) {
            std::string clause = "from<";
            for (size_t i = 0; i < types.size(); ++i) {
                if (i > 0) {
                    clause += ", ";
                }
                clause += types.at(i);
            }
            clause += ">()";
            return clause;
        }

        /**
         *  Whether the FROM sqlite_orm infers would drop a source it is left to infer because a
         *  join brings in an aliased source of the same table. For every join sqlite_orm erases
         *  from the tables it collected the first one of the same name, and the collected set is
         *  ordered by table and alias, so `("users", "")` goes before `("users", "a")`:
         *  `FROM users JOIN users AS x ON x.a = users.a + 1` came out as `JOIN "users" "a" ON …`
         *  with no FROM for `"users"` — `SQL logic error`. A `from<Users>()` keeps the plain source.
         *  An aliased leading source goes the same way: `FROM t AS x JOIN t AS z USING(Id)` came
         *  out as `FROM "t" "a", "t" "b" JOIN "t" "b"`, the plain `"t"` the USING column names
         *  erased in place of `"a"`, and with an ON of the two aliases alone `"a"` was erased
         *  itself (card 643). A `from<alias_a<T>>()` keeps the aliased source.
         */
        bool inferredFromDropsSelfJoinedSource(const CodeGeneratorContext& context,
                                               const std::vector<FromClauseItem>& fromClause) {
            const auto emissions = fromItemEmissions(context, fromClause, 0u);
            for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
                const auto& joinTable = fromClause.at(joinIndex).table;
                if (emissions.at(joinIndex) != FromItemEmission::joinClause || !joinTable.alias ||
                    !context.fromSourceAlias(joinTable)) {
                    continue;
                }
                const auto tableKey = normalizeSqlIdentifier(joinTable.tableName);
                for (size_t index = 0; index < fromClause.size(); ++index) {
                    const auto& table = fromClause.at(index).table;
                    if (emissions.at(index) == FromItemEmission::inferred &&
                        (!table.alias || context.fromSourceAlias(table)) &&
                        normalizeSqlIdentifier(table.tableName) == tableKey) {
                        return true;
                    }
                }
            }
            return false;
        }

        /**
         *  Whether the FROM sqlite_orm infers would drop an aliased source because a NATURAL join
         *  brings in the same table. `natural_join<T>()` names no column, so the table it erases
         *  from the ones collected is the first of its name the code mentions — the alias, where
         *  the code reads the table through the alias alone: `FROM t AS x NATURAL JOIN t` read as
         *  `x.Id` came out as `SELECT "a"."Id" NATURAL JOIN "t"`, with no FROM at all — `SQL
         *  logic error`. `natural_join<alias_b<T>>()` is written as the plain table and does the
         *  same. A `from<alias_a<T>>()` keeps the aliased source.
         */
        bool inferredFromDropsAliasedSource(const CodeGeneratorContext& context,
                                            const std::vector<FromClauseItem>& fromClause) {
            const auto emissions = fromItemEmissions(context, fromClause, 0u);
            for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
                const JoinKind kind = emittedJoinKind(context, fromClause, joinIndex);
                if (emissions.at(joinIndex) != FromItemEmission::joinClause ||
                    (kind != JoinKind::naturalInnerJoin && kind != JoinKind::naturalLeftJoin)) {
                    continue;
                }
                const auto tableKey = normalizeSqlIdentifier(fromClause.at(joinIndex).table.tableName);
                for (size_t index = 0; index < joinIndex; ++index) {
                    const auto& table = fromClause.at(index).table;
                    if (emissions.at(index) == FromItemEmission::inferred && table.alias &&
                        context.fromSourceAlias(table) && normalizeSqlIdentifier(table.tableName) == tableKey) {
                        return true;
                    }
                }
            }
            return false;
        }

        /**
         *  Whether a join clause brings in a source of a CTE the FROM reads under several names,
         *  `join<alias_b<cte_0>>(…)`. The FROM sqlite_orm infers for such a join drops the wrong
         *  source of the CTE — `FROM c AS x JOIN c AS y ON x.m < y.m` came out as `FROM "1" "b"
         *  JOIN "1" "b"`, which SQLite refuses — so the FROM is written out.
         */
        bool joinsAliasedCteSource(const CodeGeneratorContext& context, const std::vector<FromClauseItem>& fromClause) {
            const auto emissions = fromItemEmissions(context, fromClause, 0u);
            for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
                if (emissions.at(joinIndex) == FromItemEmission::joinClause &&
                    cteSourceTakesAlias(context, fromClause, fromClause.at(joinIndex).table)) {
                    return true;
                }
            }
            return false;
        }

        /**
         *  Whether a `using_(&T::c)` of a join hands the FROM sqlite_orm infers a source the SQL
         *  does not read. `using_()` takes no alias, so its column names the plain recordset —
         *  the joined table's, or for a joined CTE that of the source before it — and sqlite_orm
         *  collects that one into the FROM like any other mention. Where no source of the FROM
         *  clause is that plain recordset, it stays there: `FROM orders AS o JOIN c USING (name)`
         *  came out as `FROM "orders", "orders" "a" JOIN "1"`, every row twice; and where the
         *  aliased joined table is read as well, the join erases the plain one in its place:
         *  `FROM c JOIN orders AS o USING (name)` came out as `FROM "1", "orders" "a" JOIN
         *  "orders" "a"` — `SQL logic error` (card 662). A `from<...>()` keeps the sources read.
         */
        bool inferredFromCollectsUsingSource(CodeGeneratorContext& context,
                                             const std::vector<FromClauseItem>& fromClause,
                                             const SelectFromSources& sources) {
            const auto emissions = fromItemEmissions(context, fromClause, 0u);
            for (size_t joinIndex = 1; joinIndex < fromClause.size(); ++joinIndex) {
                const auto& joinItem = fromClause.at(joinIndex);
                const JoinKind kind = emittedJoinKind(context, fromClause, joinIndex);
                if (emissions.at(joinIndex) != FromItemEmission::joinClause || joinItem.usingColumnNames.size() != 1u ||
                    kind == JoinKind::crossJoin || kind == JoinKind::naturalInnerJoin ||
                    kind == JoinKind::naturalLeftJoin) {
                    continue;
                }
                const auto& joinTable = joinItem.table;
                const auto joinKey = normalizeSqlIdentifier(joinTable.tableName);
                const bool joinsCte = context.activeCteTypedefByTableKey.contains(joinKey);
                const auto& usingTable = joinsCte ? fromClause.at(joinIndex - 1).table : joinTable;
                const auto usingKey = normalizeSqlIdentifier(usingTable.tableName);
                const auto cteIt = context.activeCteTypedefByTableKey.find(usingKey);
                const std::string usingType = cteIt != context.activeCteTypedefByTableKey.end()
                                                  ? cteIt->second
                                                  : context.structNameForTable(usingTable.tableName);
                if (sources.covered.contains(usingType)) {
                    continue;
                }
                if (usingKey != joinKey || context.emittedTableTypes.contains(sources.allTypes.at(joinIndex))) {
                    return true;
                }
            }
            return false;
        }

    }  // namespace

    /**
     *  The single point a select's FROM sources are written out at, for the statement generator
     *  and the subquery one alike. Twice already this decision was changed in one of the two
     *  generators and left as it was in the other, so there is one of it to change.
     *
     *  It is called once every clause that can name a source has been generated, which is what
     *  makes both halves of the criterion final — `count(*)` names an aliased source from a
     *  HAVING or an ORDER BY as readily as from the result columns. `starRowType` is the row a
     *  `*` reads, empty for any other select: the star is built by the generators rather than
     *  by the expression emitter the other result columns go through, so it is recorded here
     *  to be weighed like any other mention.
     *
     *  The FROM is spelled out when leaving it implicit would get it wrong in either of two
     *  ways — it would DIFFER from what the SQL asked for (a subquery in the WHERE names its
     *  own tables, and sqlite_orm collects them into this FROM; code naming no recordset of
     *  its own leaves it with no FROM to infer), or it would LOSE an alias this select has
     *  already named. The second half cannot be vetoed: the forms that took `canNameInferredFromSources`
     *  up are already generated, and `count<alias_a<T>>()` carries no table at all, so without
     *  the clause the select would go out with no FROM whatsoever. A self-join of a plain or an
     *  aliased source with an aliased one pins the FROM too: the inferred one would DROP it, and so
     *  do a NATURAL join of the table an aliased source reads, whose inferred FROM drops the
     *  alias, and a join of an aliased CTE source, whose inferred FROM drops the wrong one, and a
     *  `using_()` whose plain recordset the inferred FROM would read beside the aliased one.
     */
    std::string selectExplicitFrom(CodeGeneratorContext& context,
                                   const SelectNode& selectNode,
                                   const SelectFromSources& sources,
                                   size_t sourcesNamedByFromClause,
                                   std::string_view starRowType) {
        if (!starRowType.empty()) {
            context.recordEmittedTableType(std::string(starRowType));
        }
        std::optional<std::vector<std::string>> fromTypes;
        const bool inferredFromWouldLoseAlias =
            context.canNameInferredFromSources && (sourcesNamedByFromClause > 0u || context.countedAliasedSource);
        if (inferredFromWouldLoseAlias) {
            fromTypes = sourcesNamedByFromClause > 0u ? sources.leadingTypes : sources.implicitTypes;
            // The clause is what the whole select is generated with, so the select is what the
            // hint underlines: no one source of it is the reason the FROM is spelled out.
            context.recordComment(sourceSpanComment(kCommentAliasedFromSources, selectNode));
        } else if (!sources.implicitTypes.empty() && clausesNameEveryMention(sources, context.ownEmittedTableTypes) &&
                   implicitFromDiffers(sources, context.emittedTableTypes, context.ownVisibleEmittedTableTypes)) {
            fromTypes = sources.implicitTypes;
        } else if (!sources.implicitTypes.empty() &&
                   (inferredFromDropsSelfJoinedSource(context, selectNode.fromClause) ||
                    inferredFromDropsAliasedSource(context, selectNode.fromClause) ||
                    joinsAliasedCteSource(context, selectNode.fromClause) ||
                    inferredFromCollectsUsingSource(context, selectNode.fromClause, sources))) {
            fromTypes = sources.implicitTypes;
        }
        for (const auto& sourceType: sources.allTypes) {
            context.recordEmittedTableType(sourceType);
        }
        if (!fromTypes) {
            // The FROM sqlite_orm infers reads every recordset the select names, a subquery's
            // and a correlated reference's included.
            context.rowIdReads.recordLevelSources(context.queryLevel, context.emittedTableTypes);
            return {};
        }
        // The plain table behind the row id of an aliased source is a source the FROM sqlite_orm
        // infers reads beside the alias, and so does the one written out.
        for (const auto& plainType: context.ownRowIdPlainTableTypes) {
            if (std::find(fromTypes->begin(), fromTypes->end(), plainType) == fromTypes->end()) {
                fromTypes->push_back(plainType);
            }
        }
        context.rowIdReads.recordLevelSources(context.queryLevel, {fromTypes->begin(), fromTypes->end()});
        return explicitFromClause(*fromTypes);
    }

    namespace {

        /**
         *  The ON comparing `columnNames` of the join at `joinIndex`, the one a USING of several
         *  columns stands for: `l.a = r.a AND l.b = r.b`, generated like any other ON. sqlite_orm's
         *  `using_()` takes one column, so the columns are compared one by one, each through the
         *  qualifier its source is read under — an alias the statement gives a source is the one
         *  name SQLite reads it by, and `c(&T::a) == c(&T::a)` over a self-join compares a row with
         *  itself. SQLite reads the left column of each name from the leftmost source before the
         *  join that has it (measured on 3.51.0: `a(x, y) JOIN b(x, z) USING (x) JOIN c USING (y,
         *  z)` takes `a.y` and `b.z`); where the batch says of no such source that it has the
         *  column, the source just before the join stands for it.
         */
        AstNodePointer joinColumnsCondition(const CodeGeneratorContext& context,
                                            const SelectNode& selectNode,
                                            size_t joinIndex,
                                            const std::vector<std::string>& columnNames) {
            const auto qualifier = [](const FromTableClause& source) -> std::string_view {
                return source.alias ? *source.alias : source.tableName;
            };
            const auto declaresColumn = [&](const FromTableClause& source, std::string_view columnName) {
                if (source.derivedSelect || !source.tableFunctionArgs.empty()) {
                    return false;
                }
                const std::string sourceKey = normalizeSqlIdentifier(source.tableName);
                if (context.activeCteTypedefByTableKey.contains(sourceKey)) {
                    return context.cteDeclaresColumn(sourceKey, columnName);
                }
                return context.findSourceTableColumn(source.tableName, columnName) != nullptr;
            };
            const auto column = [&](const FromTableClause& source, std::string_view columnName) {
                auto reference =
                    std::make_unique<QualifiedColumnRefNode>(qualifier(source), columnName, selectNode.location);
                reference->sourceSpan = selectNode.sourceSpan;
                return reference;
            };
            const FromClauseItem& joinItem = selectNode.fromClause.at(joinIndex);
            AstNodePointer condition;
            for (const std::string& columnName: columnNames) {
                const FromTableClause* left = &selectNode.fromClause.at(joinIndex - 1).table;
                for (size_t sourceIndex = 0; sourceIndex < joinIndex; ++sourceIndex) {
                    if (declaresColumn(selectNode.fromClause.at(sourceIndex).table, columnName)) {
                        left = &selectNode.fromClause.at(sourceIndex).table;
                        break;
                    }
                }
                auto equality = std::make_unique<BinaryOperatorNode>(BinaryOperator::equals,
                                                                     column(*left, columnName),
                                                                     column(joinItem.table, columnName),
                                                                     selectNode.location);
                equality->sourceSpan = selectNode.sourceSpan;
                if (!condition) {
                    condition = std::move(equality);
                    continue;
                }
                condition = std::make_unique<BinaryOperatorNode>(BinaryOperator::logicalAnd,
                                                                 std::move(condition),
                                                                 std::move(equality),
                                                                 selectNode.location);
                condition->sourceSpan = selectNode.sourceSpan;
            }
            return condition;
        }

    }  // namespace

    /** The ON a USING of several columns stands for, `joinColumnsCondition` over the columns it names. */
    AstNodePointer
    usingJoinCondition(const CodeGeneratorContext& context, const SelectNode& selectNode, size_t joinIndex) {
        return joinColumnsCondition(context,
                                    selectNode,
                                    joinIndex,
                                    selectNode.fromClause.at(joinIndex).usingColumnNames);
    }

    /**
     *  The ON a NATURAL join `naturalJoinTakesAlias` writes as a constrained join stands for: its
     *  columns compared the way `joinColumnsCondition` compares the columns of a USING. Nothing where
     *  it matches on no column, the cartesian product SQLite answers then.
     */
    AstNodePointer
    naturalJoinCondition(const CodeGeneratorContext& context, const SelectNode& selectNode, size_t joinIndex) {
        return joinColumnsCondition(
            context,
            selectNode,
            joinIndex,
            naturalJoinColumnNames(context, selectNode.fromClause, joinIndex).value_or(std::vector<std::string>{}));
    }

    /**
     *  The tables the FROM of `selectNode` names, in the form `ColumnNameScope::sourceTables`
     *  holds them: a CTE, a derived table and a table-valued function name no schema table, so
     *  each stands as an empty name there.
     */
    std::vector<std::string> fromSourceTables(const SelectNode& selectNode, const CodeGeneratorContext& context) {
        std::vector<std::string> sourceTables;
        for (const auto& fromItem: selectNode.fromClause) {
            const auto& fromTable = fromItem.table;
            const bool opaque = fromTable.derivedSelect || !fromTable.tableFunctionArgs.empty() ||
                                context.activeCteTypedefByTableKey.find(normalizeSqlIdentifier(fromTable.tableName)) !=
                                    context.activeCteTypedefByTableKey.end();
            sourceTables.push_back(opaque ? std::string() : fromTable.tableName);
        }
        return sourceTables;
    }

    /**
     *  The warnings of a FROM that reads one CTE more than once with no alias, one for each such
     *  CTE, read off the `columnSources` of the FROM. An aliased source is read through an alias
     *  of its own (`cteSourceTakesAlias`); the unaliased ones are all the one plain CTE to
     *  sqlite_orm — `FROM c, c` comes out as a single `"1"` — so the query answers other rows.
     *  The FROM names its sources with no node of their own, so the warning goes out with no
     *  anchor.
     */
    std::vector<CodegenWarning> cteReadUnderSeveralNamesWarnings(const SelectNode& selectNode,
                                                                 const std::vector<ColumnSource>& columnSources) {
        std::vector<CodegenWarning> warnings;
        if (columnSources.size() != selectNode.fromClause.size()) {
            return warnings;
        }
        std::vector<std::string> reported;
        for (size_t sourceIndex = 0; sourceIndex < columnSources.size(); ++sourceIndex) {
            const std::optional<std::string>& cteTableKey = columnSources[sourceIndex].cteTableKey;
            if (!cteTableKey || std::find(reported.begin(), reported.end(), *cteTableKey) != reported.end()) {
                continue;
            }
            const auto unaliased = std::count_if(columnSources.begin() + static_cast<std::ptrdiff_t>(sourceIndex),
                                                 columnSources.end(),
                                                 [&](const ColumnSource& source) {
                                                     return source.cteTableKey == cteTableKey && !source.alias;
                                                 });
            if (unaliased < 2) {
                continue;
            }
            reported.push_back(*cteTableKey);
            warnings.push_back(CodegenWarning{"the FROM reads CTE `" +
                                              selectNode.fromClause[sourceIndex].table.tableName +
                                              "` more than once with no alias; sqlite_orm reads those sources as one "
                                              "and the query answers other rows than SQLite's"});
        }
        return warnings;
    }

    /**
     *  The sources of `selectNode`'s FROM as `ColumnSource`s, one for each of `fromSourceTables`.
     *  Read once the aliases of the select are registered, since an aliased source is its alias.
     *  A CTE is the source of the columns it carries, however the CTE's name stands there.
     */
    std::vector<ColumnSource> fromColumnSources(const SelectNode& selectNode, CodeGeneratorContext& context) {
        std::vector<ColumnSource> columnSources;
        for (const auto& fromItem: selectNode.fromClause) {
            const auto& fromTable = fromItem.table;
            const bool opaque = fromTable.derivedSelect || !fromTable.tableFunctionArgs.empty();
            if (!opaque) {
                std::string cteKey = normalizeSqlIdentifier(fromTable.tableName);
                if (const auto cteIterator = context.activeCteTypedefByTableKey.find(cteKey);
                    cteIterator != context.activeCteTypedefByTableKey.end()) {
                    // A CTE the FROM reads more than once is read through the alias of each source.
                    std::optional<TableAliasInfo> alias;
                    if (const TableAliasInfo* sourceAlias = context.fromSourceAlias(fromTable)) {
                        alias = *sourceAlias;
                    }
                    columnSources.push_back(
                        ColumnSource{cteIterator->second, std::move(alias), std::move(cteKey), fromTable.alias});
                    continue;
                }
            }
            if (opaque) {
                columnSources.push_back(ColumnSource{{}, std::nullopt, std::nullopt, fromTable.alias});
                continue;
            }
            if (fromTable.alias) {
                if (const TableAliasInfo* alias = context.fromSourceAlias(fromTable)) {
                    columnSources.push_back(ColumnSource{alias->baseStructName, *alias, std::nullopt, fromTable.alias});
                    continue;
                }
            }
            columnSources.push_back(ColumnSource{context.structNameForTable(fromTable.tableName),
                                                 std::nullopt,
                                                 std::nullopt,
                                                 fromTable.alias});
        }
        return columnSources;
    }

}  // namespace sqlite2orm
