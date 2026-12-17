#include "codegen_select.h"
#include "codegen_compound_widening.h"
#include "codegen_context.h"
#include "codegen_select_from.h"
#include "codegen_utils.h"
#include "emitted_table_type_scope.h"
#include "parenthesized_condition_scope.h"
#include "query_level_scope.h"
#include "select_scope_columns.h"
#include <sqlite2orm/codegen.h>
#include <sqlite2orm/utils.h>

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace sqlite2orm {

    namespace {

        /** The result-column aliases of `selectNode`, as `selectResultColumnAliases` holds them. */
        std::map<std::string, const AstNode*> resultColumnAliases(const SelectNode& selectNode) {
            std::map<std::string, const AstNode*> aliases;
            for (const auto& column: selectNode.columns) {
                if (!column.alias.empty() && column.expression) {
                    aliases.emplace(toLowerAscii(stripColumnAliasQuotes(column.alias)), column.expression.get());
                }
            }
            return aliases;
        }

    }  // namespace

    CodeGenResult SelectCodeGenerator::tryCodegenSqliteSelectSubexpression(
        const SelectNode& selectNode,
        const std::vector<ResultColumnWidening>& widenedResultColumns,
        bool cteBodySelect) {
        // The `>>=` names of a CTE's column list belong to the result columns of its driving
        // SELECT, the first select entered, and not to a subquery inside one of them:
        // `abs((SELECT b FROM u)) >>= c__y`, not `abs(select(&U::b >>= c__y))`.
        const std::vector<std::string> anchorCteBindings =
            std::exchange(this->context.pendingAnchorCteBindings, std::vector<std::string>{});
        const bool drivesCte = std::exchange(this->context.pendingCteDrivingSelect, false);
        const std::vector<std::optional<std::string>> drivingNullColumnCppTypes =
            std::exchange(this->context.pendingCteDrivingNullColumnCppTypes, {});
        const std::vector<std::optional<std::string>> drivingWidenedColumnCppTypes =
            std::exchange(this->context.pendingCteDrivingWidenedColumnCppTypes, {});
        const auto drivingWidenedColumnCppType = [&](size_t colIndex) -> std::optional<std::string> {
            if (!drivesCte || colIndex >= drivingWidenedColumnCppTypes.size()) {
                return std::nullopt;
            }
            return drivingWidenedColumnCppTypes[colIndex];
        };
        struct SubselectAliasRestore {
            CodeGeneratorContext* ctx;
            SqlNameMap<std::string> savedAliases;
            SqlNameMap<TableAliasInfo> savedTableAliases;
            std::vector<FromSourceAlias> savedFromSourceAliases;
            int savedNextAliasLetter;
            std::map<std::string, std::string> savedColumnAliases;
            std::map<std::string, std::string> savedColumnAliasCpp20Vars;
            std::string savedStructName;
            std::optional<std::string> savedImplicitCte;
            std::optional<std::string> savedImplicitCteTableKey;
            std::optional<TableAliasInfo> savedImplicitSourceAlias;
            bool savedCanNameInferredFromSources;
            std::vector<std::string> savedPlainRowSourceTypes;
            std::vector<std::string> savedNaturalJoinAliasesReadPastPlainTable;
            bool savedCountedAliasedSource;
            std::optional<std::string> savedCountedLeadingCteTypedef;
            std::optional<std::vector<std::string>> savedSelectSourceTables;
            std::optional<std::vector<ColumnSource>> savedSelectColumnSources;
            std::map<std::string, const AstNode*> savedResultColumnAliases;

            SubselectAliasRestore(CodeGeneratorContext* context) :
                ctx(context), savedAliases(context->fromTableAliasToStructName),
                savedTableAliases(context->activeTableAliases), savedFromSourceAliases(context->fromSourceAliases),
                savedNextAliasLetter(context->nextAliasLetter), savedColumnAliases(context->activeSelectColumnAliases),
                savedColumnAliasCpp20Vars(context->activeSelectColumnAliasCpp20Vars),
                savedStructName(context->structName),
                // Taken with `exchange`, not `move`: moving out of an engaged `std::optional`
                // leaves it engaged over an emptied string, and a subquery whose own FROM names no
                // CTE then read that leftover as its implicit CTE source and spelled its columns
                // `column<>("b")` — a form sqlite_orm has no overload for. The subquery sets these
                // from its own FROM clause below, so it has to start out with neither.
                savedImplicitCte(std::exchange(context->implicitSingleSourceCteTypedef, std::nullopt)),
                savedImplicitCteTableKey(std::exchange(context->implicitCteFromTableKeyNorm, std::nullopt)),
                savedImplicitSourceAlias(std::exchange(context->implicitSourceAlias, std::nullopt)),
                savedCanNameInferredFromSources(context->canNameInferredFromSources),
                savedPlainRowSourceTypes(context->sourcesWrittenWithoutAlias),
                savedNaturalJoinAliasesReadPastPlainTable(context->naturalJoinAliasesReadPastPlainTable),
                savedCountedAliasedSource(context->countedAliasedSource),
                savedCountedLeadingCteTypedef(context->countedLeadingCteTypedef),
                savedSelectSourceTables(context->selectSourceTables),
                savedSelectColumnSources(std::exchange(context->selectColumnSources, std::nullopt)),
                // The result list of the subquery sees no alias, its own or one of the query around it.
                savedResultColumnAliases(std::exchange(context->selectResultColumnAliases, {})) {}

            ~SubselectAliasRestore() {
                ctx->fromTableAliasToStructName = std::move(savedAliases);
                ctx->activeTableAliases = std::move(savedTableAliases);
                ctx->fromSourceAliases = std::move(savedFromSourceAliases);
                ctx->nextAliasLetter = savedNextAliasLetter;
                ctx->activeSelectColumnAliases = std::move(savedColumnAliases);
                ctx->activeSelectColumnAliasCpp20Vars = std::move(savedColumnAliasCpp20Vars);
                ctx->structName = std::move(savedStructName);
                ctx->implicitSingleSourceCteTypedef = std::move(savedImplicitCte);
                ctx->implicitCteFromTableKeyNorm = std::move(savedImplicitCteTableKey);
                ctx->implicitSourceAlias = std::move(savedImplicitSourceAlias);
                ctx->canNameInferredFromSources = savedCanNameInferredFromSources;
                ctx->sourcesWrittenWithoutAlias = std::move(savedPlainRowSourceTypes);
                ctx->naturalJoinAliasesReadPastPlainTable = std::move(savedNaturalJoinAliasesReadPastPlainTable);
                ctx->countedAliasedSource = savedCountedAliasedSource;
                ctx->countedLeadingCteTypedef = std::move(savedCountedLeadingCteTypedef);
                ctx->selectSourceTables = std::move(savedSelectSourceTables);
                ctx->selectColumnSources = std::move(savedSelectColumnSources);
                ctx->selectResultColumnAliases = std::move(savedResultColumnAliases);
            }
        } restore{&this->context};
        EmittedTableTypeScope emittedTableTypes{&this->context};
        const QueryLevelScope queryLevel{this->context};

        std::vector<CodegenWarning> subWarnings;
        std::vector<DecisionPoint> subDecisionPoints;

        if (selectNode.groupBy) {
            subWarnings.push_back("GROUP BY in subquery is not yet mapped to sqlite_orm select(...)");
            return CodeGenResult{{}, {}, std::move(subWarnings)};
        }
        if (selectNode.having) {
            subWarnings.push_back("HAVING without GROUP BY in subquery is not mapped to sqlite_orm select(...)");
            return CodeGenResult{{}, {}, std::move(subWarnings)};
        }
        if (selectNode.offsetValue && !selectNode.limitValue) {
            subWarnings.push_back("OFFSET without LIMIT in subquery is not yet mapped to sqlite_orm select(...)");
            return CodeGenResult{{}, {}, std::move(subWarnings)};
        }

        for (const auto& fromItem: selectNode.fromClause) {
            if (fromItem.table.derivedSelect) {
                subWarnings.push_back("subselect in FROM is not supported in sqlite_orm codegen");
                return CodeGenResult{{}, {}, std::move(subWarnings)};
            }
        }
        for (const auto& fromItem: selectNode.fromClause) {
            if (auto hintWarning = tableIndexHintWarning(fromItem.table.indexHint)) {
                subWarnings.push_back(std::move(*hintWarning));
            }
        }

        this->context.selectSourceTables = fromSourceTables(selectNode, this->context);
        this->context.fromTableAliasToStructName.clear();
        this->context.activeTableAliases.clear();
        this->context.fromSourceAliases.clear();
        this->context.implicitSourceAlias.reset();
        this->context.canNameInferredFromSources = false;
        this->context.sourcesWrittenWithoutAlias.clear();
        this->context.naturalJoinAliasesReadPastPlainTable = naturalJoinAliasesReadPastPlainTable(selectNode);
        this->context.countedAliasedSource = false;
        // The letters go on from the ones the queries around it took, not from `a` again: a
        // subquery's `alias_a<Posts>` serializes as `"a"` as much as the enclosing
        // `alias_a<Users>` does, and the nearer one takes the name a correlated `a.id` names.
        auto isCteKey = [&](std::string_view tableSqlName) -> bool {
            auto key = normalizeSqlIdentifier(tableSqlName);
            return this->context.activeCteTypedefByTableKey.find(key) != this->context.activeCteTypedefByTableKey.end();
        };
        auto structForFromTable = [&](std::string_view tableSqlName) -> std::string {
            auto key = normalizeSqlIdentifier(tableSqlName);
            if (auto cteLookup = this->context.activeCteTypedefByTableKey.find(key);
                cteLookup != this->context.activeCteTypedefByTableKey.end()) {
                return cteLookup->second;
            }
            return this->context.structNameForTable(tableSqlName);
        };
        auto prefixStructNameForFromTable = [&](std::string_view tableSqlName) -> std::string {
            const auto key = normalizeSqlIdentifier(tableSqlName);
            if (this->context.activeCteTypedefByTableKey.find(key) != this->context.activeCteTypedefByTableKey.end()) {
                return toStructName(tableSqlName);
            }
            return structForFromTable(tableSqlName);
        };
        if (!selectNode.fromClause.empty()) {
            for (const auto& fromItem: selectNode.fromClause) {
                const auto& ft = fromItem.table;
                if (ft.schemaName) {
                    subWarnings.push_back("FROM clause schema qualifier '" + *ft.schemaName + "' for table '" +
                                          ft.tableName + "' is not represented in sqlite_orm mapping");
                }
                std::string mappedStructName = structForFromTable(ft.tableName);
                this->context.fromTableAliasToStructName[ft.tableName] = mappedStructName;
                const bool cteTakesAlias = cteSourceTakesAlias(this->context, selectNode.fromClause, ft);
                if (ft.alias && (!isCteKey(ft.tableName) || cteTakesAlias)) {
                    // The table name reaches the aliased source too, unless the FROM also reads
                    // the table unaliased: that source is the one the bare name qualifies. The
                    // name of a CTE does not reach it: SQLite answers `c.id` under `FROM c AS x`
                    // with "no such column".
                    const bool tableNameNamesAlias =
                        !cteTakesAlias && !fromClauseHasUnaliasedSource(selectNode.fromClause, ft.tableName);
                    bool aliasIsNew = false;
                    if (this->context.useCpp20TableAliasStyle()) {
                        std::string varName = toCppIdentifier(*ft.alias);
                        aliasIsNew = this->context.registerFromSourceAlias(
                            ft,
                            TableAliasInfo{varName, mappedStructName, ft.tableName},
                            tableNameNamesAlias);
                        this->context.declareCpp20TableAlias(
                            Cpp20TableAliasDeclaration{varName, mappedStructName, stripIdentifierQuotes(*ft.alias)});
                    } else {
                        char letter = static_cast<char>('a' + this->context.nextAliasLetter++);
                        std::string ormAlias = "alias_" + std::string(1, letter) + "<" + mappedStructName + ">";
                        aliasIsNew = this->context.registerFromSourceAlias(
                            ft,
                            TableAliasInfo{ormAlias, mappedStructName, ft.tableName},
                            tableNameNamesAlias);
                    }
                    if (aliasIsNew) {
                        this->context.fromTableAliasToStructName[*ft.alias] = mappedStructName;
                    }
                } else if (ft.alias) {
                    this->context.fromTableAliasToStructName[*ft.alias] = mappedStructName;
                }
            }
            const FromTableClause* structNameTable = &selectNode.fromClause.at(0).table;
            for (const auto& fromItem: selectNode.fromClause) {
                if (!isCteKey(fromItem.table.tableName)) {
                    structNameTable = &fromItem.table;
                    break;
                }
            }
            this->context.structName = prefixStructNameForFromTable(structNameTable->tableName);
            // The same source under its alias, for the references that name no table: they belong
            // to this source, and an aliased one answers to its alias only. The alias is looked up
            // by the source itself — a self-join has two sources of one table, and the table name
            // reaches whichever of them was registered last; two aliases may name one another.
            if (structNameTable->alias) {
                if (const TableAliasInfo* alias = this->context.fromSourceAlias(*structNameTable)) {
                    this->context.implicitSourceAlias = *alias;
                }
            }
            this->context.selectColumnSources = fromColumnSources(selectNode, this->context);
            for (CodegenWarning& warning:
                 cteReadUnderSeveralNamesWarnings(selectNode, *this->context.selectColumnSources)) {
                subWarnings.push_back(std::move(warning));
            }
        }
        if (!selectNode.fromClause.empty()) {
            const auto& firstFrom = selectNode.fromClause.at(0).table;
            const auto firstKey = normalizeSqlIdentifier(firstFrom.tableName);
            if (this->context.activeCteTypedefByTableKey.find(firstKey) !=
                this->context.activeCteTypedefByTableKey.end()) {
                bool allCte = true;
                for (const auto& fromItem: selectNode.fromClause) {
                    if (!isCteKey(fromItem.table.tableName)) {
                        allCte = false;
                        break;
                    }
                }
                if (selectNode.fromClause.size() == 1u || allCte) {
                    this->context.implicitSingleSourceCteTypedef =
                        this->context.activeCteTypedefByTableKey.at(firstKey);
                    this->context.implicitCteFromTableKeyNorm = firstKey;
                }
            }
        }

        // The driving SELECT of a CTE spells out a star sqlite_orm cannot read the CTE's columns
        // off (see `cteBodyResultColumns`), and so does every other arm of a compound body, the
        // arms of a recursive CTE among them: an arm left with `asterisk<T>()` reads the leading
        // source alone and gives the compound fewer columns than the driving SELECT spelled out.
        // Every other select — an arm of a compound outside a CTE, a subquery — spells out a bare
        // `*` over a join the way the ordinary SELECT does (see `selectResultColumns`). An arm of a
        // compound the caller reads back spells out the star it keeps where the compound widens the
        // columns at all: the widening is settled over the stars of every arm spelled out
        // (`compoundSelectResultWidening`), and `asterisk<U>()` takes no `as_optional(...)`.
        std::vector<SelectColumn> resultColumns = cteBodySelect
                                                      ? cteBodyResultColumns(this->context, selectNode, subWarnings)
                                                      : selectResultColumns(this->context, selectNode, subWarnings);
        const bool keepsStar = std::any_of(resultColumns.begin(), resultColumns.end(), [](const SelectColumn& column) {
            return !column.expression || dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
        });
        // A CTE column list names every column by `>>= c__p`, which a star cannot carry:
        // `asterisk<U>()` under `c(p, q, r, s)` mapped no column to `c__q`, and `u.*` came out as
        // `asterisk<U>() >>= c__p` (card 748). The star is spelled out so each column takes its name.
        if (keepsStar && (!widenedResultColumns.empty() || !anchorCteBindings.empty())) {
            if (auto columns = starSpelledOutResultColumns(this->context, selectNode)) {
                resultColumns = std::move(*columns);
            }
        }
        // sqlite_orm reads the columns of a CTE off its driving SELECT with
        // `extract_colref_expressions()`, which has no overload for a `distinct_t`: the whole
        // `distinct(columns(...))` stands as one numeric alias, and the CTE built over it indexes
        // past that one-element tuple. The column names come out of the same select through
        // `cte_column_names_collector<distinct_t>`, which serializes the DISTINCT with the column
        // and leaves the column unnamed. A DISTINCT over one unaliased result column is the form
        // that survives both — an expression under its numeric alias, a column under the member
        // the CTE is given below — while a `*`, several columns, an alias or a CTE column list do not.
        const bool distinctDrivesCte = drivesCte && selectNode.distinct;
        if (distinctDrivesCte && (resultColumns.size() != 1u || !resultColumns.front().expression ||
                                  !resultColumns.front().alias.empty() || !anchorCteBindings.empty())) {
            subWarnings.push_back(sourceSpanWarning(
                "DISTINCT in the driving SELECT of a CTE is mapped to sqlite_orm only over a single result column "
                "with no alias and no CTE column list: sqlite_orm reads the columns of a CTE with "
                "extract_colref_expressions(), which declares no overload for distinct(...)",
                selectNode));
            return CodeGenResult{{}, std::move(subDecisionPoints), std::move(subWarnings)};
        }

        auto expressionCode = [&](const AstNode& node) -> std::string {
            auto result = this->coordinator.generateNode(node);
            subWarnings.insert(subWarnings.end(),
                               std::make_move_iterator(result.warnings.begin()),
                               std::make_move_iterator(result.warnings.end()));
            subDecisionPoints.insert(subDecisionPoints.end(),
                                     std::make_move_iterator(result.decisionPoints.begin()),
                                     std::make_move_iterator(result.decisionPoints.end()));
            return result.code;
        };

        auto colExprWithBinding = [&](size_t colIndex, const std::string& expr) -> std::string {
            if (colIndex < anchorCteBindings.size() && !anchorCteBindings[colIndex].empty()) {
                return expr + " >>= " + anchorCteBindings[colIndex];
            }
            return expr;
        };

        // A result column the caller reads back is widened here, the way the ordinary SELECT
        // widens its own: the compound this select is an arm of decided the widening for every arm
        // at once, so that the arms keep the one common type sqlite_orm reads them back through.
        // The warnings the ordinary SELECT gives such a column are the arm's own to give, since
        // they depend on nothing but the column and the sources this arm resolves it against.
        auto colExprAsResultColumn = [&](size_t colIndex, const std::string& expr) -> std::string {
            const AstNode& columnExpression = *resultColumns.at(colIndex).expression;
            // An EXISTS has no result type in sqlite_orm wherever its select is read — a compound
            // arm, an IN list, a CTE — so its CAST is no widening any caller decides: without it
            // the select does not compile. It is `bool`, like `not exists(…)`, and no arm moves.
            if (!expr.empty() && selectResultNeedsBoolCast(columnExpression)) {
                this->context.recordComment(sourceSpanComment(kCommentExistsResultCast, columnExpression));
                return "cast<bool>(" + expr + ")";
            }
            // A literal of a compound CTE body keeps the affinity of the column of the CTE in a
            // form of its own (`CteDrivingWidenedColumns::literalArms`), which a CAST the widening
            // below writes keeps as well.
            auto keepingCteColumnAffinity = [&](std::string code) {
                const CteBodyLiteralArms& literalArms = this->context.cteBodyLiteralArms;
                if (!cteBodySelect || code.empty()) {
                    return code;
                }
                if (literalArms.arithmetic.count(&columnExpression)) {
                    this->context.recordComment(
                        sourceSpanComment(kCommentCteCompoundLiteralAffinityArithmetic, columnExpression));
                    return "c(" + code + ") + 0";
                }
                if (literalArms.strings.count(&columnExpression)) {
                    this->context.recordComment(
                        sourceSpanComment(kCommentCteCompoundLiteralAffinityConcat, columnExpression));
                    return "c(" + code + ") || \"\"";
                }
                if (const auto nullCast = literalArms.nullCasts.find(&columnExpression);
                    nullCast != literalArms.nullCasts.end()) {
                    this->context.recordComment(sourceSpanComment(nullCast->second == "std::string"
                                                                      ? kCommentCteCompoundLiteralAffinityTextNullCast
                                                                      : kCommentCteCompoundLiteralAffinityNullCast,
                                                                  columnExpression));
                    return "cast<" + nullCast->second + ">(" + code + ")";
                }
                if (literalArms.blobs.count(&columnExpression)) {
                    appendUniqueWarnings(
                        subWarnings,
                        {sourceSpanWarning(
                            "blob literal in an arm of a compound CTE after a column of a numeric affinity: sqlite_orm "
                            "binds it, and a bound parameter in an arm takes that affinity away in sqlite3 3.45 and "
                            "later, where the blob literal keeps it (`CAST(a AS INTEGER) AS v UNION ALL SELECT x'01'` "
                            "then answers `v = '7'` with no row); a CAST or an arithmetic result would turn the blob "
                            "into a number, so the arm is left bound",
                            columnExpression)});
                }
                if (literalArms.textBlobs.count(&columnExpression)) {
                    appendUniqueWarnings(
                        subWarnings,
                        {sourceSpanWarning(
                            "blob literal in an arm of a compound CTE after a column of TEXT affinity: sqlite_orm "
                            "binds it, and a bound parameter in an arm takes that affinity away in sqlite3 3.45 and "
                            "later, where the blob literal keeps it (`CAST(a AS TEXT) AS v UNION ALL SELECT x'01'` "
                            "then answers `v = 7` with no row); a CAST AS BLOB may hold a number and a concatenation "
                            "would turn the blob into text, so the arm is left bound",
                            columnExpression)});
                }
                return code;
            };
            if (colIndex >= widenedResultColumns.size()) {
                return keepingCteColumnAffinity(expr);
            }
            if (auto warning = selectResultDoublePrecisionWarning(columnExpression)) {
                appendUniqueWarnings(subWarnings, {std::move(*warning)});
            }
            if (auto warning = selectResultJsonExtractTypeWarning(columnExpression)) {
                appendUniqueWarnings(subWarnings, {std::move(*warning)});
            }
            if (auto warning = selectResultCommonArgumentTypeWarning(columnExpression, this->context)) {
                appendUniqueWarnings(subWarnings, {std::move(*warning)});
            }
            const ResultColumnWidening& widening = widenedResultColumns[colIndex];
            std::string widened = expr;
            bool castsArm = false;
            if (!cteBodySelect && !widened.empty()) {
                if (const auto readBackCppType = resultColumnReadBackCppType(this->context, columnExpression)) {
                    widened = "ifnull<" + *readBackCppType + ">(" + widened + ", nullptr)";
                }
            }
            if (widening.integerCast) {
                widened = "cast<int64_t>(" + widened + ")";
                castsArm = true;
                this->context.recordComment(sourceSpanComment(kCommentBitwiseResultCast, columnExpression));
            } else if (std::find(widening.integerCastArms.begin(), widening.integerCastArms.end(), &selectNode) !=
                       widening.integerCastArms.end()) {
                widened = "cast<int64_t>(" + widened + ")";
                castsArm = true;
                const bool int64Literal =
                    generatedValueCppType(columnExpression) == GeneratedValueCppType::integer64Literal;
                this->context.recordComment(
                    sourceSpanComment(int64Literal ? kCommentInt64LiteralResultCast : kCommentRowIdResultCast,
                                      columnExpression));
            }
            if (std::find(widening.commonCastArms.begin(), widening.commonCastArms.end(), &selectNode) !=
                widening.commonCastArms.end()) {
                widened = "cast<" + widening.commonCastCppType + ">(" + widened + ")";
                this->context.recordComment(sourceSpanComment(kCommentCompoundCommonTypeCast, columnExpression));
                castsArm = true;
            }
            if (std::find(widening.nullCastArms.begin(), widening.nullCastArms.end(), &selectNode) !=
                widening.nullCastArms.end()) {
                widened = "cast<" + widening.nullCastCppType + ">(" + widened + ")";
                this->context.recordComment(sourceSpanComment(kCommentCompoundNullArmCast, columnExpression));
                castsArm = true;
            }
            if (std::find(widening.ifnullArms.begin(), widening.ifnullArms.end(), &selectNode) !=
                widening.ifnullArms.end()) {
                widened = "ifnull<" + widening.ifnullCppType + ">(" + widened + ", nullptr)";
                this->context.recordComment(sourceSpanComment(kCommentCompoundIfnullArm, columnExpression));
                castsArm = true;
            }
            if (!castsArm) {
                widened = keepingCteColumnAffinity(std::move(widened));
            }
            const bool asOptionalArm =
                std::find(widening.asOptionalArms.begin(), widening.asOptionalArms.end(), &selectNode) !=
                widening.asOptionalArms.end();
            if (asOptionalArm || (widening.asOptionalAsPlainSelect &&
                                  selectResultNeedsAsOptional(columnExpression, selectNode, this->context))) {
                widened = "as_optional(" + widened + ")";
            }
            return widened;
        };
        // A CTE column is read back through sqlite_orm's `extract_colref_expressions`, which is
        // deleted for a `select_t`, so a subquery standing as a WHOLE column of a CTE has no form
        // there. It is that slot alone: the same subquery in the CTE's WHERE, or under a call or an
        // operator, compiles, and the emitter's answer about which node its code came out for is
        // what tells the two apart. The placeholder stands in an expression slot, so the statement
        // carrying it is left out whole rather than handed out as a header that does not build.
        auto cteColumnOrPlaceholder = [&](const AstNode& columnExpression, std::string code) -> std::string {
            if (!cteBodySelect || code.empty() || this->context.emittedSubqueryFormNode != &columnExpression) {
                return code;
            }
            CodeGenResult placeholder =
                unsupportedPlaceholder(this->context,
                                       "(SELECT ...)",
                                       "a subquery as a whole column of a CTE is not mapped to sqlite_orm codegen: "
                                       "sqlite_orm reads the columns of a CTE with extract_colref_expressions(), "
                                       "which declares no overload for a select(...)",
                                       columnExpression);
            subWarnings.insert(subWarnings.end(),
                               std::make_move_iterator(placeholder.warnings.begin()),
                               std::make_move_iterator(placeholder.warnings.end()));
            return placeholder.code;
        };
        // The driving SELECT of a CTE with no column list notes which of its result columns are
        // columns of a table alias, which the CTE then names by member (see
        // `anchorCteAliasColumnMembers`). A widened column is a cast, not that column, and stays
        // unnamed.
        const bool collectsAliasColumnMembers = cteBodySelect && this->context.collectingAnchorCteAliasColumnMembers;
        if (collectsAliasColumnMembers) {
            this->context.anchorCteAliasColumnMembers.assign(resultColumns.size(), std::string{});
            this->context.anchorCteColumnMembers.assign(resultColumns.size(), std::string{});
        }
        // The driving SELECT of a CTE notes the field each of the CTE's columns reads straight off,
        // a column of an earlier CTE included (see `cteColumnFields`), and which of them read a NOT
        // NULL column a LEFT JOIN leaves NULL, for the select reading the CTE to widen (see
        // `nullExtendedCteColumns`). The column is named by the CTE's column list, or else by the
        // alias or the column the result reads, as SQLite names it. A row id is no field of the
        // schema and is read back as the `int64_t` `rowid<U>()` is. A column computed by an
        // expression is noted as a field of the plain type the expression is generated as: `x + 1
        // AS x1` is a `double`, which a LEFT JOIN bringing the CTE in read back as 0 in a row with
        // no match (card 738).
        const auto cteColumnListIterator = this->context.cteColumnNamesByTableKey.find(this->context.anchorCteKey);
        // A CTE naming every column names a repeated one as SQLite does, `id` and then `id:1`: the
        // field and the member of the second are the ones of `id:1`, not a second `id` (card 742).
        // The name is taken by position only where the columns are the ones the names count.
        auto renamedCteColumnName = [&](size_t colIndex, size_t columnCount) -> std::optional<std::string> {
            if (!this->context.cteKeysNamingEveryColumn.contains(this->context.anchorCteKey)) {
                return std::nullopt;
            }
            const auto namesIterator = this->context.cteResultColumnNamesByTableKey.find(this->context.anchorCteKey);
            if (namesIterator == this->context.cteResultColumnNamesByTableKey.end() ||
                namesIterator->second.size() != columnCount) {
                return std::nullopt;
            }
            return namesIterator->second.at(colIndex);
        };
        auto noteCteExpressionColumnField =
            [&](const SelectColumn& column, const std::string& columnKey, const std::string& columnName) {
                std::optional<std::string> cppType =
                    selectResultColumnCppType(*column.expression, selectNode, this->context);
                // A literal and a CASE are typed by the code they are generated as: `1 AS one` is
                // the `int` constant, `'q'` the `std::string` sqlite_orm reads it back as, and a
                // CASE the `R` of its `case_<R>`. A LEFT JOIN bringing the CTE in read them back as
                // 0 and "" in a row with no match (card 751).
                if (!cppType) {
                    cppType = literalArmCppType(*column.expression);
                }
                if (const auto* caseNode = dynamic_cast<const CaseNode*>(&generatedOperandNode(*column.expression));
                    !cppType && caseNode) {
                    cppType = caseResultCppType(*caseNode, this->context);
                }
                // A three-argument iif is the common type of the two values it picks between: the
                // `int64_t` of `U::x` beside the `int` of a `0` (card 777).
                const SelectScopeColumns scope(selectNode, this->context);
                if (!cppType) {
                    cppType = iifResultCppType(*column.expression, scope.resolver(), this->context);
                }
                // An `std::optional`, an `std::unique_ptr` and a `std::nullptr_t` read a NULL back
                // as one already and are not noted. Every other type, a `std::vector<char>` blob
                // included, reads it back as an empty value: the driving SELECT widens none of its
                // columns, so the column is read back as the plain type the expression is generated as.
                if (!cppType || cppType->starts_with("std::optional<") || cppType->starts_with("std::unique_ptr<") ||
                    *cppType == "std::nullptr_t") {
                    return;
                }
                this->context.cteColumnFields[columnKey] = SourceTableColumn{columnName, *cppType};
                // An expression over the right side of a LEFT JOIN of the driving SELECT is NULL in
                // a row with no match: `u.x + 1 AS x1` over `FROM t LEFT JOIN u` read that row back
                // as 0 (card 750). So is one over a column the schema leaves nullable: `a > 1 AS v`
                // read a NULL `a` back as 0 (card 754). The select reading the CTE widens it as it
                // widens a column read off such a side. A rowid alias is typed `std::optional` but
                // holds no NULL.
                const NullExtendedReference readsNullExtendedRow = scope.nullExtension();
                auto readsNull = [&](const AstNode& reference) {
                    if (readsNullExtendedRow(reference)) {
                        return true;
                    }
                    const SourceTableColumn* field = this->context.findReferencedColumn(reference);
                    if (!field) {
                        field = this->context.cteColumnField(reference);
                    }
                    return field && field->nullable && !field->rowidAlias;
                };
                // A CASE answers a NULL of its own where it takes no branch and has no ELSE, or where
                // the branch it takes is NULL: `CASE WHEN a > 1 THEN 1 END AS v` read that row back
                // as 0 (card 756). So does a three-argument iif where the value it picks is NULL:
                // `iif(id > 0, (SELECT u.x FROM u WHERE u.id = a), 0)` read the NULL of a subquery
                // with no row back as 0 (card 777). An operator over either of them, or over a
                // scalar subquery, carries that NULL on: `(SELECT u.x FROM u WHERE u.id = a) + 1`
                // read it back as 0 too (card 784).
                const auto picksNull = [&](const AstNode& pickedValue) {
                    return pickedValueMayBeNull(pickedValue, this->context, scope.resolver(), readsNullExtendedRow);
                };
                if (carriesNullExtendedRow(*column.expression, readsNull, picksNull)) {
                    this->context.nullExtendedCteColumns[columnKey] = SourceTableColumn{columnName, *cppType};
                }
            };
        auto noteCteColumnField = [&](const SelectColumn& column, size_t colIndex, size_t columnCount) {
            const AstNode& valueNode = generatedOperandNode(*column.expression);
            const auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode);
            const auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode);
            const bool readsColumn = columnRef || qualifiedRef;
            std::string columnName;
            if (cteColumnListIterator != this->context.cteColumnNamesByTableKey.end()) {
                if (colIndex >= cteColumnListIterator->second.size()) {
                    return;
                }
                columnName = normalizeSqlIdentifier(cteColumnListIterator->second[colIndex]);
            } else if (auto renamed = renamedCteColumnName(colIndex, columnCount)) {
                columnName = std::move(*renamed);
            } else if (!column.alias.empty()) {
                columnName = toLowerAscii(stripColumnAliasQuotes(column.alias));
            } else if (readsColumn) {
                columnName = normalizeSqlIdentifier(columnRef ? columnRef->columnName : qualifiedRef->columnName);
            } else {
                return;
            }
            const std::string columnKey = this->context.anchorCteKey + "|" + columnName;
            // A NULL read as the `std::optional` of the type the arms after it give the column is a
            // field of that type holding NULL: `v` of a later `d AS (SELECT NULL AS w UNION ALL
            // SELECT v FROM c)` types `w` by it (card 769).
            if (colIndex < drivingNullColumnCppTypes.size() && drivingNullColumnCppTypes[colIndex] &&
                dynamic_cast<const NullLiteralNode*>(&valueNode)) {
                this->context.cteColumnFields[columnKey] =
                    SourceTableColumn{columnName, *drivingNullColumnCppTypes[colIndex], /*nullable=*/true};
                return;
            }
            if (!readsColumn) {
                noteCteExpressionColumnField(column, columnKey, columnName);
                // A column the arms after this select widen is read back as the type it is widened to.
                if (const auto widenedCppType = drivingWidenedColumnCppType(colIndex)) {
                    for (auto* fields: {&this->context.cteColumnFields, &this->context.nullExtendedCteColumns}) {
                        if (const auto fieldIterator = fields->find(columnKey); fieldIterator != fields->end()) {
                            fieldIterator->second.cppType = *widenedCppType;
                        }
                    }
                }
                return;
            }
            const SourceTableColumn* field = this->context.findReferencedColumn(*column.expression);
            if (!field) {
                field = this->context.cteColumnField(*column.expression);
            }
            if (field) {
                this->context.cteColumnFields[columnKey] = *field;
            }
            // A column read straight off a column of an earlier CTE that a reader widens is read
            // through the same member, and widened the same way.
            if (auto readBackCppType = cteColumnReadBackCppType(this->context, *column.expression)) {
                this->context.cteColumnReadBackCppTypes[columnKey] = std::move(*readBackCppType);
            }
            if (selectResultNeedsAsOptional(*column.expression, selectNode, this->context)) {
                this->context.nullExtendedCteColumns[columnKey] =
                    field ? *field : SourceTableColumn{columnName, "int64_t"};
            }
        };
        // A star the driving SELECT keeps, `SELECT * FROM u` read as `asterisk<U>()`, reads the
        // fields of the columns it stands for all the same: a LEFT JOIN bringing the CTE in leaves
        // them NULL, so `c.x` and `c.*` widen as they do over `SELECT id, x FROM u` (card 740).
        const bool resultKeepsStar =
            std::any_of(resultColumns.begin(), resultColumns.end(), [](const SelectColumn& column) {
                return !column.expression || dynamic_cast<const QualifiedAsteriskNode*>(column.expression.get());
            });
        if (drivesCte && resultKeepsStar) {
            if (const auto starColumns = starSpelledOutResultColumns(this->context, selectNode)) {
                for (size_t colIndex = 0; colIndex < starColumns->size(); ++colIndex) {
                    noteCteColumnField(starColumns->at(colIndex), colIndex, starColumns->size());
                }
            }
        }
        auto resultColumnCode = [&](size_t colIndex) -> std::string {
            const AstNode& columnExpression = *resultColumns.at(colIndex).expression;
            if (drivesCte && !resultKeepsStar) {
                noteCteColumnField(resultColumns.at(colIndex), colIndex, resultColumns.size());
            }
            // A NULL the driving SELECT of a compound CTE gives a column is read as the
            // `std::optional` of the type the other arms give it: sqlite_orm types the column of
            // the CTE by this select alone, and `nullptr` read every row of it back as `nullptr`
            // (card 757).
            const bool typedNull = drivesCte && colIndex < drivingNullColumnCppTypes.size() &&
                                   drivingNullColumnCppTypes[colIndex] &&
                                   dynamic_cast<const NullLiteralNode*>(&generatedOperandNode(columnExpression));
            std::string code = typedNull ? "std::optional<" + *drivingNullColumnCppTypes[colIndex] + ">()"
                                         : cteColumnOrPlaceholder(columnExpression, expressionCode(columnExpression));
            // An arm after the driving SELECT of a compound CTE that computes a wider arithmetic
            // type is read back through the type of this select all the same: `a > 1 UNION SELECT
            // 2` read the 2 back as `true` (card 753). The column is widened in C++ alone, so that
            // the CTE holds the very values SQLite computes for whatever reads it.
            if (const auto widenedCppType = drivingWidenedColumnCppType(colIndex); widenedCppType && !code.empty()) {
                code = "ifnull<" + *widenedCppType + ">(" + code + ", nullptr)";
                this->context.recordComment(sourceSpanComment(kCommentCteCompoundWidenedColumn, columnExpression));
            }
            const std::string resultColumn = colExprAsResultColumn(colIndex, code);
            if (collectsAliasColumnMembers && resultColumn == code &&
                this->context.emittedAliasColumnNode == &columnExpression) {
                this->context.anchorCteAliasColumnMembers.at(colIndex) = this->context.emittedAliasColumnMember;
            }
            if (collectsAliasColumnMembers && resultColumn == code &&
                this->context.emittedColumnNode == &columnExpression) {
                this->context.anchorCteColumnMembers.at(colIndex) = this->context.emittedColumnMember;
            }
            return colExprWithBinding(colIndex, resultColumn);
        };

        bool isStar = resultColumns.size() == 1 && !resultColumns.at(0).expression;
        const std::optional<std::string> starAlias =
            isStar ? starLeadingSourceAlias(this->context, selectNode) : std::nullopt;
        const bool starReadsPlainStruct = isStar && !starAlias;
        // A subquery answers for its own sources the way the outer select does, and settles them
        // at the same point, before the first clause is generated.
        const SelectFromSources fromSources =
            selectFromSources(this->context, selectNode.fromClause, starReadsPlainStruct);
        if (starReadsPlainStruct) {
            // Same rule as the outer star: the row comes from the plain struct, so no reference of
            // this select may name the alias.
            this->context.implicitSourceAlias.reset();
        }
        this->context.canNameInferredFromSources =
            fromSources.leadingAnyAliased && !fromSources.hasCteSource && !starReadsPlainStruct;
        this->context.countedLeadingCteTypedef =
            countedLeadingCteSource(this->context, selectNode.fromClause, fromSources);
        // The same count and the same emissions the outer select settles, for the same reason.
        const size_t sourcesNamedByFromClause =
            this->context.canNameInferredFromSources && fromSources.leadingTypes.size() > 1u
                ? fromSources.leadingTypes.size()
                : 0u;
        const auto fromEmissions = fromItemEmissions(this->context, selectNode.fromClause, sourcesNamedByFromClause);
        this->context.sourcesWrittenWithoutAlias = sourcesWrittenWithoutAlias(this->context,
                                                                              selectNode.fromClause,
                                                                              fromSources,
                                                                              fromEmissions,
                                                                              starReadsPlainStruct);
        std::string columnPart;
        if (isStar) {
            if (selectNode.fromClause.empty()) {
                subWarnings.push_back("SELECT * subexpression requires FROM for sqlite_orm asterisk<...>()");
                return CodeGenResult{{}, std::move(subDecisionPoints), std::move(subWarnings)};
            }
            const std::string& subStarRow = starAlias ? *starAlias
                                            : this->context.implicitSingleSourceCteTypedef
                                                ? *this->context.implicitSingleSourceCteTypedef
                                                : this->context.structName;
            columnPart = "asterisk<" + subStarRow + ">()";
        } else {
            // `asterisk<T>()` is the form for a result list that is a `*` and nothing else, so a
            // `*` standing next to other columns leaves the subquery unmapped; the caller places
            // the placeholder and underlines the subquery it stands for.
            for (const auto& column: resultColumns) {
                if (!column.expression) {
                    subWarnings.push_back(
                        sourceSpanWarning("a `*` result column next to other result columns is not mapped "
                                          "to sqlite_orm select(...)",
                                          selectNode));
                    return CodeGenResult{{}, std::move(subDecisionPoints), std::move(subWarnings)};
                }
            }
            if (selectNode.distinct) {
                // A trigger's WHEN clause is default-constructed by sqlite_orm, so a subquery
                // standing in one only compiles while every clause it carries has a default
                // constructor. `distinct_t`, `where_t`, `order_by_t` and a join that carries an
                // `on(...)` or a `using_(...)` declare a constructor and no default one; `from_t`,
                // `limit_t`, a cross or natural join and a named window hold nothing and do.
                this->context.recordFormWithoutDefaultConstructor("DISTINCT");
                if (resultColumns.size() == 1) {
                    columnPart = "distinct(" + resultColumnCode(0) + ")";
                } else {
                    columnPart = "distinct(columns(";
                    for (size_t i = 0; i < resultColumns.size(); ++i) {
                        if (i > 0)
                            columnPart += ", ";
                        columnPart += resultColumnCode(i);
                    }
                    columnPart += "))";
                }
            } else if (resultColumns.size() == 1) {
                columnPart = resultColumnCode(0);
            } else {
                columnPart = "columns(";
                for (size_t i = 0; i < resultColumns.size(); ++i) {
                    if (i > 0)
                        columnPart += ", ";
                    columnPart += resultColumnCode(i);
                }
                columnPart += ")";
            }
        }
        if (collectsAliasColumnMembers && distinctDrivesCte &&
            this->context.anchorCteAliasColumnMembers.front().empty()) {
            // The collector leaves a column under DISTINCT unnamed, and sqlite_orm then finds no
            // column of that name when the CTE is read; the member names it instead.
            this->context.anchorCteAliasColumnMembers.front() = this->context.anchorCteColumnMembers.front();
        }
        if (collectsAliasColumnMembers) {
            this->context.collectingAnchorCteAliasColumnMembers = false;
            std::set<std::string> readMembers;
            for (const std::string& member: this->context.anchorCteColumnMembers) {
                if (!member.empty() && !readMembers.insert(member).second) {
                    this->context.anchorCteRepeatsMember = true;
                }
            }
            // The CTE's column is named by the alias, or else by the column the result reads, and
            // sqlite_orm refers to it through the member that column is read through.
            for (size_t colIndex = 0; colIndex < resultColumns.size(); ++colIndex) {
                const std::string& member = this->context.anchorCteColumnMembers.at(colIndex);
                if (member.empty()) {
                    continue;
                }
                const SelectColumn& column = resultColumns.at(colIndex);
                std::string columnName;
                if (auto renamed = renamedCteColumnName(colIndex, resultColumns.size())) {
                    columnName = std::move(*renamed);
                } else if (!column.alias.empty()) {
                    columnName = toLowerAscii(stripColumnAliasQuotes(column.alias));
                } else if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(column.expression.get())) {
                    columnName = normalizeSqlIdentifier(columnRef->columnName);
                } else if (auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(column.expression.get())) {
                    columnName = normalizeSqlIdentifier(qualifiedRef->columnName);
                } else {
                    continue;
                }
                this->context.cteColumnMemberByPipeKey.emplace(this->context.anchorCteKey + "|" + columnName, member);
            }
            this->context.anchorCteColumnMembers.clear();
        }
        // Every clause after the result list resolves a name against its aliases first.
        this->context.selectResultColumnAliases = resultColumnAliases(selectNode);

        auto resolveJoinType = [&](const FromTableClause& ft) -> std::string {
            if (ft.alias) {
                if (const TableAliasInfo* alias = this->context.fromSourceAlias(ft)) {
                    return alias->ormAliasType;
                }
            } else if (auto it = this->context.activeTableAliases.find(ft.tableName);
                       it != this->context.activeTableAliases.end()) {
                return it->second.ormAliasType;
            }
            return structForFromTable(ft.tableName);
        };
        auto cteUsingColumnCode = [&](std::string_view tableName, std::string_view colSql) -> std::string {
            auto tableKey = normalizeSqlIdentifier(tableName);
            auto cteIt = this->context.activeCteTypedefByTableKey.find(tableKey);
            if (cteIt != this->context.activeCteTypedefByTableKey.end()) {
                std::string colKey = normalizeSqlIdentifier(colSql);
                std::string pipe = tableKey + "|" + colKey;
                auto indexedIt = this->context.withCteIndexedColVarByPipeKey.find(pipe);
                if (indexedIt != this->context.withCteIndexedColVarByPipeKey.end()) {
                    return "column<" + cteIt->second + ">(" + indexedIt->second + ")";
                }
                auto legacyIt = this->context.withCteLegacyColVarByPipeKey.find(pipe);
                if (legacyIt != this->context.withCteLegacyColVarByPipeKey.end()) {
                    return "column<" + cteIt->second + ">(" + legacyIt->second + ")";
                }
                auto cpp20It = this->context.withCteCpp20ColVarByPipeKey.find(pipe);
                if (cpp20It != this->context.withCteCpp20ColVarByPipeKey.end()) {
                    return "column<" + cteIt->second + ">(" + cpp20It->second + ")";
                }
                if (this->context.isExplicitCteColumn(tableKey, std::string(colSql))) {
                    return "column<" + cteIt->second + ">(" + identifierToCppStringLiteral(colSql) + ")";
                }
                const std::string member = this->context.cteColumnMemberPointer(tableKey, colSql);
                if (!member.empty()) {
                    return "column<" + cteIt->second + ">(" + member + ")";
                }
                return "column<" + cteIt->second + ">(" + identifierToCppStringLiteral(colSql) + ")";
            }
            const std::string tableStruct = structForFromTable(tableName);
            return "&" + tableStruct + "::" + this->context.structColumnMember(tableStruct, colSql);
        };
        auto isCteSource = [&](std::string_view tableName) -> bool {
            auto key = normalizeSqlIdentifier(tableName);
            return this->context.activeCteTypedefByTableKey.find(key) != this->context.activeCteTypedefByTableKey.end();
        };
        std::vector<std::string> tailParts;
        // The ON each USING of several columns stands for; the code generated from it may keep
        // pointers to its nodes while this select is generated.
        std::vector<AstNodePointer> usingConditions;
        for (size_t joinIndex = 1; joinIndex < selectNode.fromClause.size(); ++joinIndex) {
            const auto& joinItem = selectNode.fromClause.at(joinIndex);
            const JoinKind joinKind = emittedJoinKind(this->context, selectNode.fromClause, joinIndex);
            if (fromEmissions.at(joinIndex) != FromItemEmission::joinClause) {
                // The `from<...>()` written below stands for this item, or sqlite_orm infers it.
                continue;
            }
            const auto& leftTable = selectNode.fromClause.at(joinIndex - 1).table;
            std::string rightType = resolveJoinType(joinItem.table);
            std::string rightStruct = structForFromTable(joinItem.table.tableName);
            std::string joinCode;
            switch (joinKind) {
                case JoinKind::crossJoin:
                    joinCode = std::string(joinSqliteOrmApiName(joinKind)) + "<" + rightType + ">()";
                    break;
                case JoinKind::naturalInnerJoin:
                    if (joinItem.leadingJoinWrittenWithCross) {
                        subWarnings.push_back(naturalCrossJoinWarning(rightType));
                    }
                    joinCode = std::string(joinSqliteOrmApiName(joinKind)) + "<" + rightType + ">()";
                    break;
                case JoinKind::naturalLeftJoin:
                    subWarnings.push_back(
                        "NATURAL LEFT JOIN is not supported in sqlite_orm; generated natural_join does not match SQL "
                        "semantics");
                    joinCode = "natural_join<" + rightType + ">()";
                    break;
                default: {
                    std::string api(joinSqliteOrmApiName(joinKind));
                    if (generatedJoinLosesCrossJoinBarrier(joinItem)) {
                        subWarnings.push_back(constrainedCrossJoinWarning(joinItem, rightType));
                    }
                    if (aliasedCrossJoinLosesBarrier(this->context, selectNode.fromClause, joinIndex)) {
                        subWarnings.push_back(aliasedCrossJoinWarning(rightType));
                    }
                    if (generatedJoinKind(joinItem) == JoinKind::naturalInnerJoin) {
                        // A NATURAL join of an aliased table `naturalJoinTakesAlias` writes with its alias.
                        usingConditions.push_back(naturalJoinCondition(this->context, selectNode, joinIndex));
                        if (usingConditions.back()) {
                            joinCode = std::string(api) + "<" + rightType + ">(on(" +
                                       expressionCode(*usingConditions.back()) + "))";
                        } else {
                            joinCode = std::string(api) + "<" + rightType + ">(on(true))";
                        }
                    } else if (!joinItem.usingColumnNames.empty()) {
                        bool rightIsCte = isCteSource(joinItem.table.tableName);
                        if (joinItem.usingColumnNames.size() == 1) {
                            std::string usingCol;
                            if (rightIsCte) {
                                usingCol = cteUsingColumnCode(leftTable.tableName, joinItem.usingColumnNames.at(0));
                            } else {
                                usingCol =
                                    "&" + rightStruct + "::" +
                                    this->context.structColumnMember(rightStruct, joinItem.usingColumnNames.at(0));
                            }
                            joinCode = std::string(api) + "<" + rightType + ">(using_(" + usingCol + "))";
                        } else {
                            usingConditions.push_back(usingJoinCondition(this->context, selectNode, joinIndex));
                            joinCode = std::string(api) + "<" + rightType + ">(on(" +
                                       expressionCode(*usingConditions.back()) + "))";
                        }
                    } else if (joinItem.onExpression) {
                        joinCode = std::string(api) + "<" + rightType + ">(on(" +
                                   expressionCode(*joinItem.onExpression) + "))";
                    } else {
                        joinCode = std::string(api) + "<" + rightType + ">(on(true))";
                    }
                    break;
                }
            }
            if (joinKind != JoinKind::crossJoin && joinKind != JoinKind::naturalInnerJoin &&
                joinKind != JoinKind::naturalLeftJoin) {
                this->context.recordFormWithoutDefaultConstructor("JOIN");
            }
            tailParts.push_back(std::move(joinCode));
        }

        if (selectNode.whereClause) {
            this->context.recordFormWithoutDefaultConstructor("WHERE");
            const ParenthesizedConditionScope conditionScope{this->context, *selectNode.whereClause};
            tailParts.push_back("where(" + expressionCode(*selectNode.whereClause) + ")");
        }

        for (const auto& namedWindow: selectNode.namedWindows) {
            if (!namedWindow.definition) {
                continue;
            }
            std::string windowArgs =
                this->coordinator.codegenOverClause(*namedWindow.definition, subDecisionPoints, subWarnings);
            if (!windowArgs.empty()) {
                tailParts.push_back("window(" + identifierToCppStringLiteral(namedWindow.name) + ", " + windowArgs +
                                    ")");
            }
        }

        // SQLite resolves the ORDER BY, the LIMIT and the OFFSET of a subquery against its own FROM
        // and result aliases alone ("no such column: t.Id" for `ORDER BY t.Id` over an enclosing
        // `t`), so no name there is a correlated reference, nor one of a subquery written there.
        struct EnclosingQueriesHidden {
            CodeGeneratorContext* ctx;
            std::vector<ColumnNameScope> saved;
            explicit EnclosingQueriesHidden(CodeGeneratorContext* context) :
                ctx(context), saved(std::exchange(context->enclosingColumnNameScopes, {})) {}
            ~EnclosingQueriesHidden() {
                ctx->enclosingColumnNameScopes = std::move(saved);
            }
        } enclosingQueriesHidden{&this->context};
        if (!selectNode.orderBy.empty()) {
            this->context.recordFormWithoutDefaultConstructor("ORDER BY");
            auto formatSubOrderTerm = [&](const OrderByTerm& term) -> std::string {
                std::string orderCode = "order_by(" + expressionCode(*term.expression) + ")";
                if (term.direction == SortDirection::asc) {
                    orderCode += ".asc()";
                } else if (term.direction == SortDirection::desc) {
                    orderCode += ".desc()";
                }
                if (!term.collation.empty()) {
                    std::string collLower = toLowerAscii(term.collation);
                    if (collLower == "nocase") {
                        orderCode += ".collate_nocase()";
                    } else if (collLower == "binary") {
                        orderCode += ".collate_binary()";
                    } else if (collLower == "rtrim") {
                        orderCode += ".collate_rtrim()";
                    } else {
                        orderCode += ".collate(" + identifierToCppStringLiteral(term.collation) + ")";
                    }
                }
                if (term.nulls == NullsOrdering::first) {
                    orderCode += ".nulls_first()";
                } else if (term.nulls == NullsOrdering::last) {
                    orderCode += ".nulls_last()";
                }
                return orderCode;
            };
            if (selectNode.orderBy.size() == 1) {
                tailParts.push_back(formatSubOrderTerm(selectNode.orderBy.at(0)));
            } else {
                std::string multiCode = "multi_order_by(";
                for (size_t i = 0; i < selectNode.orderBy.size(); ++i) {
                    if (i > 0)
                        multiCode += ", ";
                    multiCode += formatSubOrderTerm(selectNode.orderBy.at(i));
                }
                multiCode += ")";
                tailParts.push_back(multiCode);
            }
        }

        if (selectNode.limitValue) {
            std::string limitPart = "limit(" + expressionCode(*selectNode.limitValue);
            if (selectNode.offsetValue) {
                limitPart += ", offset(" + expressionCode(*selectNode.offsetValue) + ")";
            }
            limitPart += ")";
            tailParts.push_back(std::move(limitPart));
        }

        // A placeholder rather than an empty result: the slots a subquery stands in answer an empty
        // one differently, and a CTE body answers it with the outer statement generated without
        // the CTE, where this select is one sqlite_orm has a form for, only not the one it means.
        if (inferredFromWouldBeInvented(selectNode, this->context)) {
            CodeGenResult carried;
            carried.decisionPoints = std::move(subDecisionPoints);
            carried.warnings = std::move(subWarnings);
            return unsupportedPlaceholder(this->context,
                                          "(SELECT ...)",
                                          std::string(kWarningSelectWithoutFromNamesTable),
                                          selectNode,
                                          std::move(carried));
        }
        // The same single point, with the same criterion, for a subquery: a correlated reference
        // to the enclosing table widens the FROM sqlite_orm infers here just like any other
        // mention, and an alias of its own is lost there just the same.
        const std::string& subStarRowType = starAlias ? *starAlias
                                            : this->context.implicitSingleSourceCteTypedef
                                                ? *this->context.implicitSingleSourceCteTypedef
                                                : this->context.structName;
        const std::string explicitFrom =
            selectExplicitFrom(this->context,
                               selectNode,
                               fromSources,
                               sourcesNamedByFromClause,
                               isStar ? std::string_view(subStarRowType) : std::string_view());

        std::string code = "select(" + columnPart;
        // Same reservation as the outer star: where `asterisk<T>()` does not name the source the
        // FROM would, pinning it down would leave the star reading a table the select no longer
        // names, so the subquery keeps the form it had.
        const bool starDisagreesWithFrom = isStar && !namesInferredSource(fromSources, subStarRowType);
        if (!explicitFrom.empty() && !starDisagreesWithFrom) {
            code += ", " + explicitFrom;
        }
        for (const auto& part: tailParts) {
            code += ", ";
            code += part;
        }
        code += ")";
        return CodeGenResult{code, std::move(subDecisionPoints), std::move(subWarnings)};
    }

}  // namespace sqlite2orm
