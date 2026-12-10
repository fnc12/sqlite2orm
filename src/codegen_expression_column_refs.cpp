#include "codegen_expression.h"
#include "codegen_context.h"
#include "codegen_utils.h"
#include "correlated_column_scope.h"
#include <sqlite2orm/utils.h>

namespace sqlite2orm {

    CodeGenResult ExpressionCodeGenerator::generateColumnRef(const ColumnRefNode* columnRef, const AstNode& astNode) {
        {
            std::string normalized = toLowerAscii(stripIdentifierQuotes(columnRef->columnName));
            auto aliasIt = this->context.activeSelectColumnAliases.find(normalized);
            if (aliasIt != this->context.activeSelectColumnAliases.end()) {
                if (this->context.useCpp20ColumnAliasStyle()) {
                    auto varIt = this->context.activeSelectColumnAliasCpp20Vars.find(normalized);
                    if (varIt != this->context.activeSelectColumnAliasCpp20Vars.end()) {
                        return CodeGenResult{varIt->second, {}};
                    }
                }
                return CodeGenResult{"get<" + aliasIt->second + ">()", {}};
            }
        }
        // A double-quoted name nothing SQLite resolves it against declares — a CHECK or a
        // generated column of the table being generated, the FROM of a query and of the queries
        // around it, the table an UPDATE or a DELETE writes, the nothing a VALUES row sees — is
        // no column reference at all: SQLite reads it as a string literal and takes the
        // statement. A qualified one it does not ("no such column: t.zz"), which is why this
        // stands under the bare form alone.
        if (const auto text = this->context.columnAsStringLiteral(columnRef->columnName)) {
            return CodeGenResult{cppStringLiteral(*text), {}};
        }
        // A name the subquery's own FROM declares no column of and one of its result columns
        // is aliased as stands for that column's expression, which SQLite reads in its place
        // — `(SELECT uid AS a FROM u WHERE a > 1)` compares `uid`. The expression is resolved
        // where the result list is, which sees no alias.
        if (const AstNode* aliased = this->context.resultColumnAliasExpression(columnRef->columnName)) {
            struct ResultListScope {
                CodeGeneratorContext& ctx;
                std::map<std::string, const AstNode*> saved;
                explicit ResultListScope(CodeGeneratorContext& context) :
                    ctx(context), saved(std::exchange(context.selectResultColumnAliases, {})) {}
                ~ResultListScope() {
                    ctx.selectResultColumnAliases = std::move(saved);
                }
            } resultList{this->context};
            return this->generateExpression(*aliased);
        }
        // A name the subquery's own FROM declares no column of is a correlated reference to the
        // enclosing query SQLite resolves it in, and it is written the way it would be there.
        if (const ColumnNameScope* correlated = this->context.correlatedColumnNameScope(columnRef->columnName)) {
            const CorrelatedColumnScope enclosingQuery{this->context, *correlated};
            return this->generateExpression(astNode);
        }
        // Inside a CREATE TABLE — a CHECK, a generated column or a DEFAULT — the name is resolved
        // against the columns that table declares, so a spelling SQLite reads as the same column is
        // written as the member the declaration produced. Anywhere else it is resolved against the
        // table behind the struct the form below names the column a member of.
        auto cppName = this->context.clauseColumnMember(columnRef->columnName);
        auto memberOf = [&](std::string_view structForReference) {
            if (this->context.constraintColumnsTableIsBeingGenerated()) {
                return cppName;
            }
            return this->context.structColumnMember(structForReference, columnRef->columnName);
        };
        // The column belongs to the source of the FROM declaring it, which over a join need not
        // be the first one: `SELECT uid FROM t JOIN u` reads `u`'s `uid`, and `&T::uid` names a
        // member `T` does not have. Over a FROM of CTEs alone that is a CTE too — `uid` of
        // `FROM a JOIN b` is `b`'s when `b` carries it.
        const ColumnSource source = this->context.implicitColumnSource(columnRef->columnName);
        if (source.cteTableKey) {
            // A CTE of the FROM declaring the column, or the first of a FROM of CTEs alone: `k` of
            // `FROM c JOIN u` is `c`'s, and `&U::k` names a member `U` does not have. It is no
            // member of the prefix structs either.
            return this->generateCteColumnRef(astNode,
                                              columnRef->columnName,
                                              source.structName,
                                              source.cteTableKey,
                                              source.alias ? &*source.alias : nullptr);
        }
        // A row id the FROM's sources declare no column of is no member of any struct.
        if (!this->context.constraintColumnsTableIsBeingGenerated()) {
            if (const auto rowIdTable = this->context.implicitRowIdTable(columnRef->columnName)) {
                const TableAliasInfo* alias =
                    source.alias && !this->context.isWrittenWithoutAlias(*source.alias) ? &*source.alias : nullptr;
                const std::string& structName = source.alias ? source.alias->baseStructName : source.structName;
                return this->generateRowIdRef(astNode, columnRef->columnName, *rowIdTable, structName, alias);
            }
        }
        this->context.registerPrefixColumn(cppName, this->context.syntheticColumnCppType(cppName));
        // A source written with no alias — the row of a bare `*` — is the plain table to
        // sqlite_orm, and so are its columns.
        if (source.alias && !this->context.isWrittenWithoutAlias(*source.alias)) {
            // The source this column belongs to is aliased in the FROM, so the column is one
            // of the alias, not of the plain table — the same form a column the SQL qualified
            // with that alias takes, and for the same reason: sqlite_orm reads `&T::x` as a
            // second, unaliased source and infers a FROM naming both.
            const auto& info = *source.alias;
            this->context.recordEmittedTableType(info.ormAliasType);
            const std::string memberPointer = "&" + info.baseStructName + "::" + memberOf(info.baseStructName);
            std::string aliasedCode = this->context.useCpp20TableAliasStyle()
                                          ? info.ormAliasType + "->*" + memberPointer
                                          : "alias_column<" + info.ormAliasType + ">(" + memberPointer + ")";
            this->context.emittedAliasColumnNode = &astNode;
            this->context.emittedAliasColumnMember = memberPointer;
            this->context.emittedColumnNode = &astNode;
            this->context.emittedColumnMember = memberPointer;
            return CodeGenResult{std::move(aliasedCode), {}, {}, {}, {}};
        }
        std::string memberPointer = "&" + source.structName + "::" + memberOf(source.structName);
        std::string columnPointer = "column<" + source.structName + ">(" + memberPointer + ")";
        this->context.emittedTableTypedColumnRef = true;
        this->context.emittedColumnNode = &astNode;
        this->context.emittedColumnMember = memberPointer;
        this->context.recordEmittedTableType(source.structName);
        if (this->context.columnRefUnderLogicalNot) {
            // Only the column-pointer form survives under a NOT, so there is no style left to
            // decide between and no decision point to offer.
            this->context.emittedColumnPointerUnderLogicalNot = true;
            return CodeGenResult{std::move(columnPointer), {}, {}, {}, {}};
        }
        const bool useColumnPtr = policyEquals(this->context.codeGenPolicy, "column_ref_style", "column_pointer");
        const std::string& emittedCol = useColumnPtr ? columnPointer : memberPointer;
        const std::string chosenCol = useColumnPtr ? "column_pointer" : "member_pointer";
        // options lists every variant (the chosen one included); the consumer decides how to
        // present the selection.
        return CodeGenResult{
            emittedCol,
            {DecisionPoint{
                this->context.nextDecisionPointId++,
                "column_ref_style",
                chosenCol,
                emittedCol,
                {Option{"member_pointer", memberPointer, "direct member pointer"},
                 Option{"column_pointer", columnPointer, "explicit mapped type (inheritance / ambiguity)"}}}},
            {},
            {},
            {}};
    }

    CodeGenResult ExpressionCodeGenerator::generateRowIdRef(const AstNode& reference,
                                                            std::string_view columnName,
                                                            std::string_view tableName,
                                                            const std::string& structName,
                                                            const TableAliasInfo* alias,
                                                            bool correlated) {
        const std::string function = toLowerAscii(stripIdentifierQuotes(columnName));
        if (!alias) {
            if (correlated) {
                this->context.recordCorrelatedTableType(structName);
            } else {
                this->context.recordEmittedTableType(structName);
            }
            this->context.rowIdFunctionNodes.insert(&reference);
            return CodeGenResult{function + "<" + structName + ">()", {}};
        }
        this->context.recordEmittedTableType(alias->ormAliasType);
        if (const SourceTableColumn* rowidAlias = this->context.aliasRowIdColumn(*alias, columnName)) {
            const std::string memberPointer =
                "&" + alias->baseStructName +
                "::" + this->context.structColumnMember(alias->baseStructName, rowidAlias->sqlName);
            std::string code = this->context.useCpp20TableAliasStyle()
                                   ? alias->ormAliasType + "->*" + memberPointer
                                   : "alias_column<" + alias->ormAliasType + ">(" + memberPointer + ")";
            this->context.emittedAliasColumnNode = &reference;
            this->context.emittedAliasColumnMember = memberPointer;
            this->context.emittedColumnNode = &reference;
            this->context.emittedColumnMember = memberPointer;
            return CodeGenResult{std::move(code), {}};
        }
        // `alias_column<A>()` takes a member of the aliased struct alone, and `rowid<A>()` writes no
        // alias for SQLite to resolve. The plain table's row id is the one form that compiles, and
        // sqlite_orm reads that table as one more source of the FROM, a FROM written out included
        // (`ownRowIdPlainTableTypes`). Not from a subquery, though: the subquery writes its own
        // FROM and pins nothing of the enclosing query's. Which FROM the row id ends up reading is
        // known once the statement is generated, and so is the warning (`RowIdReadLog`).
        if (!this->context.generatingCorrelatedColumn) {
            this->context.ownRowIdPlainTableTypes.insert(structName);
        }
        this->context.recordEmittedTableType(structName);
        this->context.rowIdFunctionNodes.insert(&reference);
        std::string code = function + "<" + structName + ">()";
        this->context.rowIdReads.recordAliasRowId(RowIdReadLog::AliasRowId{
            &reference,
            reference.sourceSpan,
            reference.sourceSpan.text.empty() ? std::string(columnName) : reference.sourceSpan.text,
            code,
            structName,
            stripIdentifierQuotes(tableName),
            this->context.queryLevels,
            this->context.queryLevel});
        return CodeGenResult{std::move(code), {}};
    }

    CodeGenResult ExpressionCodeGenerator::generateCteColumnRef(const AstNode& astNode,
                                                                std::string_view columnName,
                                                                const std::string& cteTypedef,
                                                                const std::optional<std::string>& cteTableKey,
                                                                const TableAliasInfo* alias) {
        // Every form below names that CTE — or the alias of the source, where the FROM reads the
        // CTE under several names — whichever of them the column takes. A source the statement
        // writes with no alias, the row of a bare `*`, is the plain CTE, and so are its columns.
        if (alias && this->context.isWrittenWithoutAlias(*alias)) {
            alias = nullptr;
        }
        this->context.recordEmittedTableType(alias ? alias->ormAliasType : cteTypedef);
        const auto cteColumn = [&](const std::string& column) -> CodeGenResult {
            if (!alias) {
                return CodeGenResult{"column<" + cteTypedef + ">(" + column + ")", {}, {}, {}};
            }
            if (this->context.useCpp20TableAliasStyle()) {
                return CodeGenResult{alias->ormAliasType + "->*" + column, {}, {}, {}};
            }
            return CodeGenResult{"alias_column<" + alias->ormAliasType + ">(" + column + ")", {}, {}, {}};
        };
        // sqlite_orm names the column of a CTE reading `column<cte_0>(&T::x)` — or `column<cte_0>(c__x)`
        // of a column list — by that member too, and finds no column of it by its SQL name: a CTE
        // over this one is read back through the same member.
        const auto memberColumn = [&](const std::string& member) -> CodeGenResult {
            this->context.emittedColumnNode = &astNode;
            this->context.emittedColumnMember = member;
            if (alias) {
                this->context.emittedAliasColumnNode = &astNode;
                this->context.emittedAliasColumnMember = member;
            }
            return cteColumn(member);
        };
        const auto monikerColumn = [&](const std::string& moniker, const std::string& column) -> CodeGenResult {
            return CodeGenResult{(alias ? alias->ormAliasType : moniker) + "->*" + column, {}, {}, {}};
        };
        if (cteTableKey) {
            const std::string colKey = normalizeSqlIdentifier(columnName);
            const std::string pipe = *cteTableKey + "|" + colKey;
            if (this->context.withCteCpp20Monikers()) {
                auto monIt = this->context.withCteCpp20MonikerVarByCteKey.find(*cteTableKey);
                auto colIt = this->context.withCteCpp20ColVarByPipeKey.find(pipe);
                if (monIt != this->context.withCteCpp20MonikerVarByCteKey.end() &&
                    colIt != this->context.withCteCpp20ColVarByPipeKey.end()) {
                    return monikerColumn(monIt->second, colIt->second);
                }
                if (monIt != this->context.withCteCpp20MonikerVarByCteKey.end()) {
                    if (!this->context.isExplicitCteColumn(*cteTableKey, columnName)) {
                        const std::string member = this->context.cteColumnMemberPointer(*cteTableKey, columnName);
                        if (!member.empty()) {
                            return monikerColumn(monIt->second, member);
                        }
                    }
                }
            }
            if (this->context.withCteLegacyColalias()) {
                auto colIt = this->context.withCteLegacyColVarByPipeKey.find(pipe);
                if (colIt != this->context.withCteLegacyColVarByPipeKey.end()) {
                    return memberColumn(colIt->second);
                }
            }
            {
                auto indexedIt = this->context.withCteIndexedColVarByPipeKey.find(pipe);
                if (indexedIt != this->context.withCteIndexedColVarByPipeKey.end()) {
                    return memberColumn(indexedIt->second);
                }
            }
        }
        if (cteTableKey) {
            const std::string fallbackPipe = *cteTableKey + "|" + normalizeSqlIdentifier(columnName);
            auto indexedIt = this->context.withCteIndexedColVarByPipeKey.find(fallbackPipe);
            if (indexedIt != this->context.withCteIndexedColVarByPipeKey.end()) {
                return memberColumn(indexedIt->second);
            }
            if (this->context.isExplicitCteColumn(*cteTableKey, columnName)) {
                return cteColumn(identifierToCppStringLiteral(columnName));
            }
            const std::string member = this->context.cteColumnMemberPointer(*cteTableKey, columnName);
            if (!member.empty()) {
                return memberColumn(member);
            }
        }
        return cteColumn(identifierToCppStringLiteral(columnName));
    }

    CodeGenResult ExpressionCodeGenerator::generateQualifiedColumnRef(const QualifiedColumnRefNode* qualifiedRef) {
        std::vector<CodegenWarning> qualWarnings;
        if (qualifiedRef->schemaName) {
            qualWarnings.push_back(
                "schema-qualified column " + std::string(*qualifiedRef->schemaName) + "." +
                std::string(qualifiedRef->tableName) + "." + std::string(qualifiedRef->columnName) +
                " is not represented in sqlite_orm mapping; generated column reference uses table `" +
                std::string(qualifiedRef->tableName) + "` only");
        }
        // The qualifier names a CTE — itself, or the alias a FROM reads it under: `x.nm` of
        // `FROM c AS x` is `c`'s column, written the way it is with no qualifier — the struct
        // behind the CTE's typedef has no member of it to name. A FROM reading the CTE under
        // several names reads each source through its own alias, `alias_column<alias_a<cte_0>>`
        // (`cteSourceTakesAlias`). A subquery reading the CTE of an enclosing query it names a
        // column of writes both as the one plain CTE, which is warned of here.
        if (const auto cteSource = this->context.qualifierCteSource(*qualifiedRef); cteSource.cteTableKey) {
            const std::string& cteTableKey = *cteSource.cteTableKey;
            if (cteSource.readByNearerFrom) {
                qualWarnings.push_back(sourceSpanWarning(
                    std::string(qualifiedRef->tableName) + "." + std::string(qualifiedRef->columnName) +
                        " is a column of CTE `" + cteTableKey +
                        "` of an enclosing query, and the subquery's FROM reads that CTE as well; generated code "
                        "writes no alias for a CTE source, so sqlite_orm reads them as one and the query answers "
                        "other rows than SQLite's",
                    *qualifiedRef));
            }
            CodeGenResult cteColumn =
                this->generateCteColumnRef(*qualifiedRef,
                                           qualifiedRef->columnName,
                                           this->context.activeCteTypedefByTableKey.at(cteTableKey),
                                           cteSource.cteTableKey,
                                           cteSource.alias ? &*cteSource.alias : nullptr);
            cteColumn.warnings.insert(cteColumn.warnings.begin(),
                                      std::make_move_iterator(qualWarnings.begin()),
                                      std::make_move_iterator(qualWarnings.end()));
            return cteColumn;
        }
        // A qualifier the query at hand names no source by is one of an enclosing query, and the
        // column a correlated reference to its row: `a.id` of `FROM users a` inside `EXISTS (SELECT
        // 1 FROM posts p WHERE p.user_id = a.id)` is written as it is in that query — through its
        // alias, or as the plain table where that query writes none — and not as a member of a
        // struct `A` nothing declares.
        if (const ColumnNameScope* enclosing = this->context.qualifierEnclosingScope(*qualifiedRef)) {
            const std::optional<std::string> shadowedTable =
                this->context.qualifierTableShadowedByNearerFrom(*qualifiedRef, *enclosing);
            CodeGenResult correlated;
            {
                const CorrelatedColumnScope enclosingQuery{this->context, *enclosing};
                correlated = this->generateQualifiedColumnRef(qualifiedRef);
            }
            if (shadowedTable) {
                correlated.warnings.push_back(sourceSpanWarning(
                    std::string(qualifiedRef->tableName) + "." + std::string(qualifiedRef->columnName) +
                        " is a column of an enclosing query's source that sqlite_orm writes as plain table " +
                        stripIdentifierQuotes(*shadowedTable) +
                        ", and a nearer FROM reads that table with no alias as well; SQLite resolves the "
                        "generated column to the nearer row",
                    *qualifiedRef));
            }
            return correlated;
        }
        std::string tableKey = std::string(qualifiedRef->tableName);
        // Two sources of the FROM may take one name in different spellings — SQLite takes such a
        // FROM — and each is read through its own alias; a column both of them could answer for
        // is written as the first one's, but SQLite refuses the reference.
        if (this->context.qualifierIsAmbiguous(*qualifiedRef)) {
            qualWarnings.push_back(sourceSpanWarning(
                "SQLite reports ambiguous column name: " + std::string(qualifiedRef->tableName) + "." +
                    std::string(qualifiedRef->columnName) + " — more than one source of the FROM is named " +
                    stripIdentifierQuotes(qualifiedRef->tableName),
                *qualifiedRef));
        }
        // The alias of a source sqlite_orm gets with no alias written is no name the statement
        // has: `get_all<Users>(...)` over `FROM users a` writes a plain `"users"`, so `a.id` is
        // that table's column, `"users"."id"`, and not an `"a"."id"` SQLite answers with
        // "no such column".
        if (const TableAliasInfo* alias = this->context.qualifierAlias(*qualifiedRef)) {
            const auto& info = *alias;
            if (!this->context.constraintColumnsTableIsBeingGenerated() &&
                this->context.columnIsImplicitRowId(info.tableName, qualifiedRef->columnName)) {
                CodeGenResult rowId = this->generateRowIdRef(*qualifiedRef,
                                                             qualifiedRef->columnName,
                                                             info.tableName,
                                                             info.baseStructName,
                                                             &info);
                rowId.warnings.insert(rowId.warnings.begin(),
                                      std::make_move_iterator(qualWarnings.begin()),
                                      std::make_move_iterator(qualWarnings.end()));
                return rowId;
            }
            const std::string colCpp = this->context.structColumnMember(info.baseStructName, qualifiedRef->columnName);
            this->context.registerPrefixColumn(colCpp, this->context.syntheticColumnCppType(colCpp));
            this->context.recordEmittedTableType(info.ormAliasType);
            const std::string memberPointer = "&" + info.baseStructName + "::" + colCpp;
            std::string code;
            if (this->context.useCpp20TableAliasStyle()) {
                code = info.ormAliasType + "->*" + memberPointer;
            } else {
                code = "alias_column<" + info.ormAliasType + ">(" + memberPointer + ")";
            }
            this->context.emittedAliasColumnNode = qualifiedRef;
            this->context.emittedAliasColumnMember = memberPointer;
            this->context.emittedColumnNode = qualifiedRef;
            this->context.emittedColumnMember = memberPointer;
            return CodeGenResult{std::move(code), {}, std::move(qualWarnings), {}, {}};
        }
        auto aliasIt = this->context.fromTableAliasToStructName.find(tableKey);
        const std::string* statementStruct = this->context.statementTableAliasStruct(tableKey);
        std::string structForColumn = aliasIt != this->context.fromTableAliasToStructName.end() ? aliasIt->second
                                      : statementStruct                                         ? *statementStruct
                                                        : this->context.structNameForTable(qualifiedRef->tableName);
        if (statementStruct && this->context.statementTableReadUnaliased()) {
            qualWarnings.push_back(sourceSpanWarning(
                std::string(qualifiedRef->tableName) + "." + std::string(qualifiedRef->columnName) +
                    " is a column of the row the statement changes, but sqlite_orm takes no alias for it and "
                    "writes the column as one of table " +
                    stripIdentifierQuotes(this->context.statementTableAlias->tableName) +
                    ", which a subquery reading that table without an alias resolves to its own row",
                *qualifiedRef));
        } else if (!statementStruct && aliasIt == this->context.fromTableAliasToStructName.end() &&
                   this->context.statementTableAlias &&
                   normalizeSqlIdentifier(tableKey) ==
                       normalizeSqlIdentifier(this->context.statementTableAlias->tableName)) {
            // SQLite names a table given an alias by that alias alone.
            qualWarnings.push_back(sourceSpanWarning(
                "SQLite reports no such column: " + std::string(qualifiedRef->tableName) + "." +
                    std::string(qualifiedRef->columnName) + " — the statement names table " +
                    stripIdentifierQuotes(this->context.statementTableAlias->tableName) + " by its alias " +
                    stripIdentifierQuotes(this->context.statementTableAlias->alias) + " only",
                *qualifiedRef));
        }
        // The row id of the table the qualifier names — the one the statement changes under its
        // alias, the one a source sqlite_orm writes unaliased reads, or the qualifier itself — is
        // no member of its struct.
        if (!this->context.constraintColumnsTableIsBeingGenerated()) {
            const auto aliasInfo = this->context.activeTableAliases.find(tableKey);
            const bool namesStatementAlias =
                this->context.statementTableAlias &&
                normalizeSqlIdentifier(tableKey) == normalizeSqlIdentifier(this->context.statementTableAlias->alias);
            const std::string qualifiedTable = statementStruct || namesStatementAlias
                                                   ? this->context.statementTableAlias->tableName
                                               : aliasIt != this->context.fromTableAliasToStructName.end() &&
                                                       aliasInfo != this->context.activeTableAliases.end()
                                                   ? aliasInfo->second.tableName
                                                   : tableKey;
            if (this->context.columnIsImplicitRowId(qualifiedTable, qualifiedRef->columnName)) {
                CodeGenResult rowId = this->generateRowIdRef(*qualifiedRef,
                                                             qualifiedRef->columnName,
                                                             qualifiedTable,
                                                             structForColumn,
                                                             nullptr,
                                                             statementStruct != nullptr);
                rowId.warnings = std::move(qualWarnings);
                return rowId;
            }
        }
        // A CHECK may qualify the column with the table it is declared on, and that is the one
        // qualifier the table being generated answers for. A qualifier naming another table is
        // that table's column — SQLite refuses such a CREATE TABLE ("no such column: o.k") — so
        // it is written as that table declares it. Outside a CREATE TABLE the name is resolved
        // against the table behind the struct the qualifier maps to, alias or not.
        std::string colCpp;
        if (this->context.constraintColumnsAreOfTable(qualifiedRef->tableName)) {
            colCpp = this->context.clauseColumnMember(qualifiedRef->columnName);
        } else if (this->context.constraintColumnsTableIsBeingGenerated()) {
            colCpp = this->context.sourceColumnMember(qualifiedRef->tableName, qualifiedRef->columnName);
        } else {
            colCpp = this->context.structColumnMember(structForColumn, qualifiedRef->columnName);
        }
        this->context.registerPrefixColumn(colCpp, this->context.syntheticColumnCppType(colCpp));
        if (statementStruct) {
            this->context.recordCorrelatedTableType(structForColumn);
        } else {
            this->context.recordEmittedTableType(structForColumn);
        }
        std::string memberPointer = "&" + structForColumn + "::" + colCpp;
        std::string columnPointer = "column<" + structForColumn + ">(" + memberPointer + ")";
        this->context.emittedColumnNode = qualifiedRef;
        this->context.emittedColumnMember = memberPointer;
        if (this->context.columnRefUnderLogicalNot) {
            // Only the column-pointer form survives under a NOT, so there is no style left to
            // decide between and no decision point to offer.
            this->context.emittedColumnPointerUnderLogicalNot = true;
            return CodeGenResult{std::move(columnPointer), {}, std::move(qualWarnings), {}, {}};
        }
        const bool useQColPtr = policyEquals(this->context.codeGenPolicy, "column_ref_style", "column_pointer");
        const std::string& emittedQ = useQColPtr ? columnPointer : memberPointer;
        const std::string chosenQ = useQColPtr ? "column_pointer" : "member_pointer";
        // options lists every variant (the chosen one included).
        return CodeGenResult{
            emittedQ,
            {DecisionPoint{
                this->context.nextDecisionPointId++,
                "column_ref_style",
                chosenQ,
                emittedQ,
                {Option{"member_pointer", memberPointer, "direct member pointer"},
                 Option{"column_pointer", columnPointer, "explicit mapped type (inheritance / ambiguity)"}}}},
            std::move(qualWarnings),
            {},
            {}};
    }

    CodeGenResult ExpressionCodeGenerator::generateQualifiedAsterisk(const QualifiedAsteriskNode* qualifiedAsterisk) {
        std::vector<CodegenWarning> qualifiedAsteriskWarnings;
        if (qualifiedAsterisk->schemaName) {
            qualifiedAsteriskWarnings.push_back("schema-qualified SELECT result column " +
                                                *qualifiedAsterisk->schemaName + "." + qualifiedAsterisk->tableName +
                                                ".* is not represented in sqlite_orm; generated code uses asterisk<" +
                                                toStructName(qualifiedAsterisk->tableName) + ">() (table type only)");
        }
        // `y.*` over `FROM c AS y` reads CTE `c`: its row is the CTE's, written through the alias
        // only where the FROM reads that CTE under several names, as its columns are.
        if (!qualifiedAsterisk->schemaName) {
            if (const ColumnSource* cteSource = this->context.qualifiedStarCteSource(qualifiedAsterisk->tableName)) {
                const TableAliasInfo* alias = cteSource->alias ? &*cteSource->alias : nullptr;
                if (alias && this->context.isWrittenWithoutAlias(*alias)) {
                    alias = nullptr;
                }
                const std::string starType = alias ? alias->ormAliasType : cteSource->structName;
                this->context.recordEmittedTableType(starType);
                return CodeGenResult{"asterisk<" + starType + ">()", {}, {}};
            }
        }
        auto tableAliasIt = this->context.activeTableAliases.find(qualifiedAsterisk->tableName);
        if (tableAliasIt != this->context.activeTableAliases.end()) {
            this->context.recordEmittedTableType(tableAliasIt->second.ormAliasType);
            return CodeGenResult{"asterisk<" + tableAliasIt->second.ormAliasType + ">()",
                                 {},
                                 std::move(qualifiedAsteriskWarnings)};
        }
        std::string asteriskStruct = this->context.structNameForTable(qualifiedAsterisk->tableName);
        this->context.recordEmittedTableType(asteriskStruct);
        return CodeGenResult{"asterisk<" + asteriskStruct + ">()", {}, std::move(qualifiedAsteriskWarnings)};
    }

}  // namespace sqlite2orm
