#include "codegen_context.h"

#include "codegen_utils.h"

#include <sqlite2orm/utils.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace sqlite2orm {

    void CodeGeneratorContext::markExpression(SpannedCode& code, const AstNode& expression) const {
        if (this->codeGenPolicy && this->codeGenPolicy->recordExpressionSpans) {
            code.markGeneratedFrom(expression);
        }
    }

    bool CodeGeneratorContext::useCpp20ColumnAliasStyle() const {
        if (this->columnAliasStyleOverride) {
            // Internal override used to render the C++20 alternative for the options list; ungated.
            return *this->columnAliasStyleOverride == "cpp20_literal";
        }
        return cpp20Allowed(this->codeGenPolicy) &&
               policyEquals(this->codeGenPolicy, "column_alias_style", "cpp20_literal");
    }

    bool CodeGeneratorContext::useCpp20TableAliasStyle() const {
        if (this->withCteCpp20Monikers()) {
            return true;
        }
        return cpp20Allowed(this->codeGenPolicy) && policyEquals(this->codeGenPolicy, "table_alias_style", "cpp20");
    }

    void CodeGeneratorContext::declareCpp20TableAlias(Cpp20TableAliasDeclaration declaration) {
        for (const auto& declared: this->cpp20TableAliasDeclarations) {
            if (declared.variableName == declaration.variableName &&
                declared.baseStructName == declaration.baseStructName && declared.sqlAlias == declaration.sqlAlias) {
                return;
            }
        }
        this->cpp20TableAliasDeclarations.push_back(std::move(declaration));
    }

    bool CodeGeneratorContext::withCteLegacyColalias() const {
        return this->activeWithCteStyle && *this->activeWithCteStyle == "legacy_colalias";
    }

    bool CodeGeneratorContext::withCteCpp20Monikers() const {
        return this->activeWithCteStyle && *this->activeWithCteStyle == "cpp20_monikers";
    }

    bool CodeGeneratorContext::columnRefIsSelectAliasNoWrap(const ColumnRefNode& ref) const {
        if (!this->useCpp20ColumnAliasStyle()) {
            return false;
        }
        std::string normalized = toLowerAscii(stripIdentifierQuotes(ref.columnName));
        return this->activeSelectColumnAliasCpp20Vars.find(normalized) != this->activeSelectColumnAliasCpp20Vars.end();
    }

    bool CodeGeneratorContext::isExplicitCteColumn(std::string_view cteKeyNorm, std::string_view columnName) const {
        auto it = this->cteColumnNamesByTableKey.find(std::string(cteKeyNorm));
        if (it == this->cteColumnNamesByTableKey.end()) {
            return false;
        }
        std::string normalizedCol = normalizeSqlIdentifier(columnName);
        for (const auto& colName: it->second) {
            if (normalizeSqlIdentifier(colName) == normalizedCol) {
                return true;
            }
        }
        return false;
    }

    bool CodeGeneratorContext::cteDeclaresColumn(std::string_view cteKeyNorm, std::string_view columnName) const {
        const auto namesIterator = this->cteResultColumnNamesByTableKey.find(std::string(cteKeyNorm));
        if (namesIterator == this->cteResultColumnNamesByTableKey.end()) {
            return false;
        }
        const std::vector<std::string>& names = namesIterator->second;
        return std::find(names.begin(), names.end(), normalizeSqlIdentifier(columnName)) != names.end();
    }

    std::optional<bool> CodeGeneratorContext::cteNamesColumn(std::string_view cteKeyNorm,
                                                             std::string_view columnName) const {
        if (this->cteKeysNamingEveryColumn.find(std::string(cteKeyNorm)) == this->cteKeysNamingEveryColumn.end()) {
            return std::nullopt;
        }
        return this->cteDeclaresColumn(cteKeyNorm, columnName);
    }

    std::string CodeGeneratorContext::cteColumnMemberPointer(std::string_view cteKeyNorm,
                                                             std::string_view columnName) const {
        const auto memberIterator =
            this->cteColumnMemberByPipeKey.find(std::string(cteKeyNorm) + "|" + normalizeSqlIdentifier(columnName));
        if (memberIterator != this->cteColumnMemberByPipeKey.end()) {
            return memberIterator->second;
        }
        const auto baseIterator = this->cteBaseStructByKey.find(std::string(cteKeyNorm));
        if (baseIterator == this->cteBaseStructByKey.end()) {
            return {};
        }
        return "&" + baseIterator->second + "::" + this->structColumnMember(baseIterator->second, columnName);
    }

    const SourceTableColumn* CodeGeneratorContext::nullExtendedCteColumn(std::string_view cteKeyNorm,
                                                                         std::string_view columnName) const {
        if (this->nullExtendedCteColumns.empty()) {
            return nullptr;
        }
        const auto iterator =
            this->nullExtendedCteColumns.find(std::string(cteKeyNorm) + "|" + normalizeSqlIdentifier(columnName));
        return iterator != this->nullExtendedCteColumns.end() ? &iterator->second : nullptr;
    }

    const SourceTableColumn* CodeGeneratorContext::cteColumnField(std::string_view cteKeyNorm,
                                                                  std::string_view columnName) const {
        const auto iterator =
            this->cteColumnFields.find(std::string(cteKeyNorm) + "|" + normalizeSqlIdentifier(columnName));
        return iterator != this->cteColumnFields.end() ? &iterator->second : nullptr;
    }

    std::optional<std::pair<std::string, std::string_view>>
    CodeGeneratorContext::cteColumnReference(const AstNode& node) const {
        const AstNode& valueNode = generatedOperandNode(node);
        std::optional<std::string> cteKey;
        std::string_view columnName;
        if (auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode)) {
            cteKey = this->qualifierCteTableKey(*qualifiedRef);
            columnName = qualifiedRef->columnName;
        } else if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode)) {
            // The same order `findReferencedColumn` asks in: an alias of the result list and a
            // correlated name are read through something other than this select's CTE.
            columnName = columnRef->columnName;
            if (this->activeSelectColumnAliases.contains(toLowerAscii(stripIdentifierQuotes(columnName))) ||
                this->resultColumnAliasExpression(columnName) || this->correlatedColumnNameScope(columnName)) {
                return std::nullopt;
            }
            // The CTE of the FROM declaring the column, as the emitter writes it: `w` of
            // `FROM c, d` is `column<cte_1>(…)`, not a column of the first CTE.
            cteKey = this->implicitColumnSource(columnName).cteTableKey;
        }
        return cteKey ? std::optional{std::pair<std::string, std::string_view>{*cteKey, columnName}} : std::nullopt;
    }

    const SourceTableColumn* CodeGeneratorContext::nullExtendedCteColumn(const AstNode& node) const {
        if (this->nullExtendedCteColumns.empty()) {
            return nullptr;
        }
        const auto reference = this->cteColumnReference(node);
        return reference ? this->nullExtendedCteColumn(reference->first, reference->second) : nullptr;
    }

    const SourceTableColumn* CodeGeneratorContext::cteColumnField(const AstNode& node) const {
        if (this->cteColumnFields.empty()) {
            return nullptr;
        }
        const auto reference = this->cteColumnReference(node);
        return reference ? this->cteColumnField(reference->first, reference->second) : nullptr;
    }

    void CodeGeneratorContext::registerSourceTable(std::string_view tableName,
                                                   std::vector<SourceTableColumn> columns,
                                                   bool hasRowid) {
        const std::string tableKey = normalizeSqlIdentifier(tableName);
        this->sourceTableColumnsByNormalizedName[tableKey] = std::move(columns);
        if (hasRowid) {
            this->sourceTablesWithoutRowid.erase(tableKey);
        } else {
            this->sourceTablesWithoutRowid.insert(tableKey);
        }
    }

    const SourceTableColumn* CodeGeneratorContext::findSourceTableColumn(std::string_view tableName,
                                                                         std::string_view columnName) const {
        const auto tableIterator = this->sourceTableColumnsByNormalizedName.find(normalizeSqlIdentifier(tableName));
        if (tableIterator == this->sourceTableColumnsByNormalizedName.end()) {
            return nullptr;
        }
        const std::string normalizedColumn = normalizeSqlIdentifier(columnName);
        for (const SourceTableColumn& sourceTableColumn: tableIterator->second) {
            if (normalizeSqlIdentifier(sourceTableColumn.sqlName) == normalizedColumn) {
                return &sourceTableColumn;
            }
        }
        return nullptr;
    }

    bool CodeGeneratorContext::isSourceTableKnown(std::string_view tableName) const {
        return this->sourceTableColumnsByNormalizedName.contains(normalizeSqlIdentifier(tableName));
    }

    bool CodeGeneratorContext::sourceTableHasRowid(std::string_view tableName) const {
        return this->isSourceTableKnown(tableName) &&
               !this->sourceTablesWithoutRowid.contains(normalizeSqlIdentifier(tableName));
    }

    bool CodeGeneratorContext::columnIsImplicitRowId(std::string_view tableName, std::string_view columnName) const {
        return isImplicitRowIdName(columnName) && this->sourceTableHasRowid(tableName) &&
               !this->findSourceTableColumn(tableName, columnName);
    }

    const SourceTableColumn* CodeGeneratorContext::sourceTableRowidAlias(std::string_view tableName) const {
        const auto tableIterator = this->sourceTableColumnsByNormalizedName.find(normalizeSqlIdentifier(tableName));
        if (tableIterator == this->sourceTableColumnsByNormalizedName.end()) {
            return nullptr;
        }
        const auto aliasIterator = std::find_if(tableIterator->second.begin(),
                                                tableIterator->second.end(),
                                                [](const SourceTableColumn& column) {
                                                    return column.rowidAlias;
                                                });
        return aliasIterator != tableIterator->second.end() ? &*aliasIterator : nullptr;
    }

    const SourceTableColumn* CodeGeneratorContext::aliasRowIdColumn(const TableAliasInfo& alias,
                                                                    std::string_view columnName) const {
        return this->columnIsImplicitRowId(alias.tableName, columnName) ? this->sourceTableRowidAlias(alias.tableName)
                                                                        : nullptr;
    }

    std::optional<std::vector<const SourceTableColumn*>>
    CodeGeneratorContext::sourceTablePrimaryKey(std::string_view tableName) const {
        const auto tableIterator = this->sourceTableColumnsByNormalizedName.find(normalizeSqlIdentifier(tableName));
        if (tableIterator == this->sourceTableColumnsByNormalizedName.end()) {
            return std::nullopt;
        }
        std::vector<const SourceTableColumn*> keyColumns;
        for (const SourceTableColumn& sourceTableColumn: tableIterator->second) {
            keyColumns.insert(keyColumns.end(), sourceTableColumn.primaryKeyTerms, &sourceTableColumn);
        }
        return keyColumns;
    }

    std::optional<std::string> CodeGeneratorContext::constraintColumnMember(std::string_view columnName) const {
        if (!this->constraintColumnsTableIsBeingGenerated()) {
            return toCppIdentifier(columnName);
        }
        const auto memberIterator =
            this->constraintColumnMemberByNormalizedName.find(normalizeSqlIdentifier(columnName));
        if (memberIterator == this->constraintColumnMemberByNormalizedName.end()) {
            return std::nullopt;
        }
        return memberIterator->second;
    }

    std::string CodeGeneratorContext::clauseColumnMember(std::string_view columnName) {
        if (!this->constraintColumnsTableIsBeingGenerated()) {
            return toCppIdentifier(columnName);
        }
        const auto member = this->constraintColumnMember(columnName);
        if (member && this->clauseColumnRule != ClauseColumnRule::noColumn) {
            return *member;
        }
        // Either the table declares no column of that name, or the clause takes no column reference
        // at all: there is no member this clause may be written from, and the site that asked for
        // the expression answers with a diagnostic instead of with the clause.
        this->refusedClauseColumns.push_back(stripIdentifierQuotes(columnName));
        return member.value_or(toCppIdentifier(columnName));
    }

    std::optional<std::string> CodeGeneratorContext::clauseColumnAsStringLiteral(std::string_view columnName) const {
        if (!this->constraintColumnsTableIsBeingGenerated() || this->clauseColumnRule == ClauseColumnRule::noColumn) {
            return std::nullopt;
        }
        if (columnName.size() < 2 || columnName.front() != '"' || columnName.back() != '"') {
            return std::nullopt;
        }
        if (this->constraintColumnMember(columnName)) {
            return std::nullopt;
        }
        // SQLite reads a double-quoted name as a string only where it resolves to nothing at all,
        // and a CHECK of a rowid table resolves `"rowid"`, `"oid"` and `"_rowid_"` to the implicit
        // row id: the name is that row id there and not a string, so it is answered like any other
        // name no member may be written from.
        if (this->clauseColumnRule == ClauseColumnRule::columnOrRowIdOrDoubleQuotedString &&
            isImplicitRowIdName(columnName)) {
            return std::nullopt;
        }
        return sqlStringLiteralText(columnName);
    }

    std::optional<std::string> CodeGeneratorContext::columnAsStringLiteral(std::string_view columnName) const {
        if (this->constraintColumnsTableIsBeingGenerated()) {
            return this->clauseColumnAsStringLiteral(columnName);
        }
        if (columnName.size() < 2 || columnName.front() != '"' || columnName.back() != '"') {
            return std::nullopt;
        }
        const std::string aliasKey = toLowerAscii(stripColumnAliasQuotes(columnName));
        if (this->activeSelectColumnAliases.count(aliasKey) || this->selectResultColumnAliases.count(aliasKey)) {
            return std::nullopt;
        }
        if (this->scopeDeclaresColumn(this->columnNameScope(), columnName) != false) {
            return std::nullopt;
        }
        for (const ColumnNameScope& enclosing: this->enclosingColumnNameScopes) {
            if (this->scopeDeclaresColumn(enclosing, columnName) != false) {
                return std::nullopt;
            }
        }
        return sqlStringLiteralText(columnName);
    }

    std::vector<std::string> CodeGeneratorContext::takeRefusedClauseColumns() {
        return std::exchange(this->refusedClauseColumns, {});
    }

    bool CodeGeneratorContext::constraintColumnsTableIsBeingGenerated() const {
        return !this->constraintColumnTableNameNormalized.empty();
    }

    bool CodeGeneratorContext::constraintColumnsAreOfTable(std::string_view tableName) const {
        return this->constraintColumnsTableIsBeingGenerated() &&
               normalizeSqlIdentifier(tableName) == this->constraintColumnTableNameNormalized;
    }

    std::string CodeGeneratorContext::sourceColumnMember(std::string_view tableName,
                                                         std::string_view columnName) const {
        if (const SourceTableColumn* declared = this->findSourceTableColumn(tableName, columnName)) {
            return toCppIdentifier(declared->sqlName);
        }
        return toCppIdentifier(columnName);
    }

    std::string CodeGeneratorContext::structColumnMember(std::string_view structName,
                                                         std::string_view columnName) const {
        if (const SourceTableColumn* declared = this->findStructColumn(structName, columnName)) {
            return toCppIdentifier(declared->sqlName);
        }
        return toCppIdentifier(columnName);
    }

    const SourceTableColumn* CodeGeneratorContext::findStructColumn(std::string_view structName,
                                                                    std::string_view columnName) const {
        // The struct a source table's rows are read into is `toStructName` of its name, and two SQL
        // names differing only in case name one table, so the match is case-insensitive; two tables
        // of one batch read into struct names that differ only in case answer nothing at all.
        const std::string structKey = toLowerAscii(structName);
        if (structKey.empty()) {
            return nullptr;
        }
        const std::vector<SourceTableColumn>* tableColumns = nullptr;
        for (const auto& [tableKey, columns]: this->sourceTableColumnsByNormalizedName) {
            if (toLowerAscii(toStructName(tableKey)) != structKey) {
                continue;
            }
            if (tableColumns) {
                return nullptr;
            }
            tableColumns = &columns;
        }
        if (!tableColumns) {
            return nullptr;
        }
        const std::string normalizedColumn = normalizeSqlIdentifier(columnName);
        for (const SourceTableColumn& column: *tableColumns) {
            if (normalizeSqlIdentifier(column.sqlName) == normalizedColumn) {
                return &column;
            }
        }
        return nullptr;
    }

    namespace {

        /**
         *  The field a column of the aliased source `alias` is read back through: the member of its
         *  base struct the SQL names, or the rowid alias a row id of it is written as.
         */
        const SourceTableColumn* aliasReferencedColumn(const CodeGeneratorContext& context,
                                                       const TableAliasInfo& alias,
                                                       std::string_view columnName) {
            if (const SourceTableColumn* column = context.findStructColumn(alias.baseStructName, columnName)) {
                return column;
            }
            return context.aliasRowIdColumn(alias, columnName);
        }

    }  // namespace

    const SourceTableColumn* CodeGeneratorContext::findReferencedColumn(const AstNode& node) const {
        // A COLLATE or a unary plus generates its operand and nothing else, so the column named
        // under one is the column the expression is built over.
        const AstNode& valueNode = generatedOperandNode(node);
        // `column<cte_0>(&U::y)` is typed by the field `&U::y` is. Which field that is the schema
        // does not say, but the CTE noted it for a column a LEFT JOIN of its body null-extends.
        if (const SourceTableColumn* cteColumn = this->nullExtendedCteColumn(node)) {
            return cteColumn;
        }
        // What a reference is read back as is the type of the field the form the emitter wrote
        // names it a member of, so what is asked here is which struct that form names — and not
        // which table of the batch happens to declare a column of that name.
        if (auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode)) {
            if (this->qualifierCteTableKey(*qualifiedRef)) {
                // The form names the CTE — `column<cte_0>(…)` — and sqlite_orm types it out of
                // the SELECT the CTE was built from, which the schema of the batch does not say.
                return nullptr;
            }
            const std::string tableKey(qualifiedRef->tableName);
            // A correlated column is a member of the struct the enclosing query names it by.
            if (const ColumnNameScope* enclosing = this->qualifierEnclosingScope(*qualifiedRef)) {
                if (const TableAliasInfo* alias = this->qualifierAlias(*qualifiedRef)) {
                    return aliasReferencedColumn(*this, *alias, qualifiedRef->columnName);
                }
                const auto fromIterator = enclosing->fromTableAliasToStructName.find(tableKey);
                return this->findStructColumn(fromIterator != enclosing->fromTableAliasToStructName.end()
                                                  ? fromIterator->second
                                                  : enclosing->structName,
                                              qualifiedRef->columnName);
            }
            if (const auto aliasIterator = this->activeTableAliases.find(tableKey);
                aliasIterator != this->activeTableAliases.end()) {
                if (const TableAliasInfo* alias = this->qualifierAlias(*qualifiedRef)) {
                    return aliasReferencedColumn(*this, *alias, qualifiedRef->columnName);
                }
                return this->findStructColumn(aliasIterator->second.baseStructName, qualifiedRef->columnName);
            }
            if (const auto fromIterator = this->fromTableAliasToStructName.find(tableKey);
                fromIterator != this->fromTableAliasToStructName.end()) {
                return this->findStructColumn(fromIterator->second, qualifiedRef->columnName);
            }
            if (const std::string* statementStruct = this->statementTableAliasStruct(tableKey)) {
                return this->findStructColumn(*statementStruct, qualifiedRef->columnName);
            }
            // Whatever the qualifier is, the reference comes out a member of the struct that name
            // maps to: a view of the batch answers nothing here, since the schema this reads
            // holds the CREATE TABLEs alone and not the fields a view's struct is built with.
            return this->findStructColumn(toStructName(qualifiedRef->tableName), qualifiedRef->columnName);
        }
        if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode)) {
            const std::string normalized = toLowerAscii(stripIdentifierQuotes(columnRef->columnName));
            if (this->activeSelectColumnAliases.find(normalized) != this->activeSelectColumnAliases.end()) {
                // The form is `get<Alias>()`, typed by the expression the alias was declared over.
                return nullptr;
            }
            if (this->resultColumnAliasExpression(columnRef->columnName)) {
                // The form is the expression the alias stands for, which names no column itself.
                return nullptr;
            }
            // A correlated reference is written a member of the enclosing query's source, so that
            // is the field it is read back through.
            if (const ColumnNameScope* correlated = this->correlatedColumnNameScope(columnRef->columnName)) {
                if (correlated->implicitSingleSourceCteTypedef) {
                    return nullptr;
                }
                const ColumnSource source = this->implicitColumnSource(*correlated, columnRef->columnName);
                if (source.cteTableKey) {
                    return nullptr;
                }
                return this->findStructColumn(source.alias ? source.alias->baseStructName : source.structName,
                                              columnRef->columnName);
            }
            if (this->implicitSingleSourceCteTypedef) {
                // Every other form a reference that names no table takes under a single CTE source
                // names that CTE, so no field of a source table is read.
                return nullptr;
            }
            // A reference that names no table belongs to the source of the select declaring it —
            // or, where that source carries a SQL alias, to the alias's base struct, the one the
            // `alias_column<…>(&T::x)` form names.
            const ColumnSource source = this->implicitColumnSource(columnRef->columnName);
            if (source.cteTableKey) {
                // A column of a CTE is no field of a source table either.
                return nullptr;
            }
            if (source.alias && !this->isWrittenWithoutAlias(*source.alias)) {
                return aliasReferencedColumn(*this, *source.alias, columnRef->columnName);
            }
            return this->findStructColumn(source.alias ? source.alias->baseStructName : source.structName,
                                          columnRef->columnName);
        }
        return nullptr;
    }

    ColumnNameScope CodeGeneratorContext::columnNameScope() const {
        return ColumnNameScope{this->structName,
                               this->implicitSourceAlias,
                               this->implicitSingleSourceCteTypedef,
                               this->implicitCteFromTableKeyNorm,
                               this->selectSourceTables,
                               this->selectColumnSources,
                               this->fromTableAliasToStructName,
                               this->activeTableAliases,
                               this->fromSourceAliases,
                               this->sourcesWrittenWithoutAlias,
                               this->queryLevel};
    }

    ColumnSource CodeGeneratorContext::implicitColumnSource(std::string_view columnName) const {
        return this->implicitColumnSource(this->columnNameScope(), columnName);
    }

    ColumnSource CodeGeneratorContext::implicitColumnSource(const ColumnNameScope& scope,
                                                            std::string_view columnName) const {
        // A FROM of CTEs alone falls back to its first CTE, the one a column no source declares
        // is written of.
        ColumnSource firstSource =
            scope.implicitSingleSourceCteTypedef
                ? ColumnSource{*scope.implicitSingleSourceCteTypedef, std::nullopt, scope.implicitCteFromTableKeyNorm}
                : ColumnSource{scope.structName, scope.implicitSourceAlias};
        if (!scope.sourceTables || !scope.columnSources || scope.sourceTables->size() != scope.columnSources->size()) {
            return firstSource;
        }
        const ColumnSource* declaringSource = nullptr;
        for (size_t sourceIndex = 0; sourceIndex < scope.sourceTables->size(); ++sourceIndex) {
            const std::string& tableName = (*scope.sourceTables)[sourceIndex];
            const ColumnSource& source = (*scope.columnSources)[sourceIndex];
            const bool declares = source.cteTableKey ? this->cteDeclaresColumn(*source.cteTableKey, columnName)
                                                     : !tableName.empty() && !source.structName.empty() &&
                                                           this->findSourceTableColumn(tableName, columnName);
            if (!declares) {
                continue;
            }
            if (declaringSource) {
                // Sources of a CTE the FROM reads under several names, each through its own alias:
                // `id` of `FROM c AS x JOIN c AS y USING (id)` is the left one's, as SQLite answers
                // it. The plain CTE is no source of that FROM at all.
                return declaringSource->cteTableKey && declaringSource->alias ? *declaringSource : firstSource;
            }
            declaringSource = &source;
        }
        if (declaringSource) {
            return *declaringSource;
        }
        if (const auto rowIdSource = implicitRowIdSourceIndex(scope, columnName)) {
            return (*scope.columnSources)[*rowIdSource];
        }
        return firstSource;
    }

    std::optional<size_t> CodeGeneratorContext::implicitRowIdSourceIndex(const ColumnNameScope& scope,
                                                                         std::string_view columnName) const {
        if (!isImplicitRowIdName(columnName) || !scope.sourceTables || !scope.columnSources ||
            scope.sourceTables->size() != scope.columnSources->size()) {
            return std::nullopt;
        }
        // A source that may declare the name — a CTE, or a table the batch does not say the
        // columns of — leaves it what it was: a column.
        std::optional<size_t> rowIdSource;
        for (size_t sourceIndex = 0; sourceIndex < scope.sourceTables->size(); ++sourceIndex) {
            const std::string& tableName = (*scope.sourceTables)[sourceIndex];
            const ColumnSource& source = (*scope.columnSources)[sourceIndex];
            if (source.cteTableKey) {
                if (this->cteNamesColumn(*source.cteTableKey, columnName) != false) {
                    return std::nullopt;
                }
                continue;
            }
            if (tableName.empty() || source.structName.empty() || !this->isSourceTableKnown(tableName) ||
                this->findSourceTableColumn(tableName, columnName)) {
                return std::nullopt;
            }
            if (!rowIdSource && this->sourceTableHasRowid(tableName)) {
                rowIdSource = sourceIndex;
            }
        }
        return rowIdSource;
    }

    std::optional<std::string> CodeGeneratorContext::implicitRowIdTable(std::string_view columnName) const {
        const ColumnNameScope scope = this->columnNameScope();
        if (!scope.sourceTables) {
            // An UPDATE or a DELETE reads the one table it changes.
            if (this->statementTableName && this->columnIsImplicitRowId(*this->statementTableName, columnName)) {
                return *this->statementTableName;
            }
            return std::nullopt;
        }
        const auto rowIdSource = implicitRowIdSourceIndex(scope, columnName);
        if (!rowIdSource) {
            return std::nullopt;
        }
        return (*scope.sourceTables)[*rowIdSource];
    }

    bool CodeGeneratorContext::isWrittenWithoutAlias(const TableAliasInfo& alias) const {
        return std::find(this->sourcesWrittenWithoutAlias.begin(),
                         this->sourcesWrittenWithoutAlias.end(),
                         alias.ormAliasType) != this->sourcesWrittenWithoutAlias.end();
    }

    namespace {

        /** The aliased sources of the FROM at hand whose alias names `name` in any spelling. */
        std::vector<const TableAliasInfo*> sourcesAliasedAs(const std::vector<FromSourceAlias>& fromSourceAliases,
                                                            std::string_view name) {
            std::vector<const TableAliasInfo*> sources;
            const std::string key = normalizeSqlIdentifier(name);
            for (const auto& sourceAlias: fromSourceAliases) {
                if (normalizeSqlIdentifier(sourceAlias.alias) == key) {
                    sources.push_back(&sourceAlias.info);
                }
            }
            return sources;
        }

        /**
         *  The source of a FROM `qualifier` names in SQL: by its alias where it has one, else by
         *  its own name. A table under an alias is no name of its source to SQLite.
         */
        const ColumnSource* sourceNamedBy(const std::optional<std::vector<std::string>>& sourceTables,
                                          const std::optional<std::vector<ColumnSource>>& columnSources,
                                          std::string_view qualifier) {
            if (!sourceTables || !columnSources || sourceTables->size() != columnSources->size()) {
                return nullptr;
            }
            const std::string key = normalizeSqlIdentifier(qualifier);
            for (size_t sourceIndex = 0; sourceIndex < columnSources->size(); ++sourceIndex) {
                const ColumnSource& source = (*columnSources)[sourceIndex];
                const std::string writtenName = source.sqlAlias      ? *source.sqlAlias
                                                : source.cteTableKey ? *source.cteTableKey
                                                                     : (*sourceTables)[sourceIndex];
                if (!writtenName.empty() && normalizeSqlIdentifier(writtenName) == key) {
                    return &source;
                }
            }
            return nullptr;
        }

    }

    const TableAliasInfo* CodeGeneratorContext::qualifierAlias(const QualifiedColumnRefNode& reference) const {
        // A correlated column is written in the names of the query it is a column of.
        if (const ColumnNameScope* enclosing = this->qualifierEnclosingScope(reference)) {
            return this->qualifierAliasIn(enclosing->activeTableAliases,
                                          enclosing->fromSourceAliases,
                                          enclosing->sourcesWrittenWithoutAlias,
                                          reference);
        }
        return this->qualifierAliasIn(this->activeTableAliases,
                                      this->fromSourceAliases,
                                      this->sourcesWrittenWithoutAlias,
                                      reference);
    }

    const TableAliasInfo* CodeGeneratorContext::qualifierAliasIn(const SqlNameMap<TableAliasInfo>& activeAliases,
                                                                 const std::vector<FromSourceAlias>& sourceAliases,
                                                                 const std::vector<std::string>& writtenWithoutAlias,
                                                                 const QualifiedColumnRefNode& reference) const {
        const auto aliasIt = activeAliases.find(reference.tableName);
        if (aliasIt == activeAliases.end()) {
            return nullptr;
        }
        const TableAliasInfo* alias = &aliasIt->second;
        // Of the sources the qualifier names, SQLite takes the one declaring the column.
        const auto sources = sourcesAliasedAs(sourceAliases, reference.tableName);
        if (sources.size() > 1u) {
            const auto declaring = this->sourcesAnsweringFor(sources, reference.columnName);
            if (declaring.size() == 1u) {
                alias = declaring.front();
            }
        }
        if (std::find(writtenWithoutAlias.begin(), writtenWithoutAlias.end(), alias->ormAliasType) !=
            writtenWithoutAlias.end()) {
            return nullptr;
        }
        return alias;
    }

    std::optional<std::string>
    CodeGeneratorContext::qualifierCteTableKey(const QualifiedColumnRefNode& reference) const {
        return this->qualifierCteSource(reference).cteTableKey;
    }

    CodeGeneratorContext::QualifierCteSource
    CodeGeneratorContext::qualifierCteSource(const QualifiedColumnRefNode& reference) const {
        const std::string qualifier = normalizeSqlIdentifier(reference.tableName);
        auto namedSource = [&](const std::optional<std::vector<std::string>>& sourceTables,
                               const std::optional<std::vector<ColumnSource>>& columnSources) {
            return sourceNamedBy(sourceTables, columnSources, reference.tableName);
        };
        const auto cteOfName = [&]() -> std::optional<std::string> {
            if (this->activeCteTypedefByTableKey.find(qualifier) != this->activeCteTypedefByTableKey.end()) {
                return qualifier;
            }
            return std::nullopt;
        };
        // Sources the qualifier names that lack the column send SQLite to the queries around:
        // `u.nick` under `FROM c AS u` is the enclosing `users AS u`'s where `c` has no `nick`.
        auto namesSourceAnswering = [&](const std::optional<std::vector<std::string>>& sourceTables,
                                        const std::optional<std::vector<ColumnSource>>& columnSources) {
            const ColumnSource* source = namedSource(sourceTables, columnSources);
            return source && !(!this->enclosingColumnNameScopes.empty() &&
                               this->qualifiedSourcesLackColumn(sourceTables, columnSources, reference))
                       ? source
                       : nullptr;
        };
        if (const ColumnSource* source = namesSourceAnswering(this->selectSourceTables, this->selectColumnSources)) {
            return QualifierCteSource{source->cteTableKey, false, source->alias};
        }
        auto readsCte = [](const std::optional<std::vector<ColumnSource>>& columnSources,
                           const std::string& cteTableKey) {
            return columnSources &&
                   std::any_of(columnSources->begin(), columnSources->end(), [&](const ColumnSource& source) {
                       return source.cteTableKey == cteTableKey;
                   });
        };
        // Another name of the FROM at hand — a table name reaching its aliased source — keeps
        // the query from looking further out. The name of a CTE the FROM reads under an alias
        // does not: SQLite resolves `c.id` under `FROM c AS y` to a `c` of an enclosing query.
        if (this->fromTableAliasToStructName.find(reference.tableName) != this->fromTableAliasToStructName.end() &&
            !readsCte(this->selectColumnSources, qualifier)) {
            return QualifierCteSource{cteOfName(), false};
        }
        // The CTEs the FROMs nearer than the scope the qualifier names read: one of them read
        // there too is written as the same plain CTE, and the nearer one shadows it in the SQL.
        for (auto scope = this->enclosingColumnNameScopes.rbegin(); scope != this->enclosingColumnNameScopes.rend();
             ++scope) {
            if (const ColumnSource* source = namesSourceAnswering(scope->sourceTables, scope->columnSources)) {
                bool readByNearerFrom = false;
                // A source read through an alias of its own is no plain CTE a nearer FROM shadows.
                if (source->cteTableKey && !source->alias) {
                    readByNearerFrom = readsCte(this->selectColumnSources, *source->cteTableKey) ||
                                       std::any_of(this->enclosingColumnNameScopes.rbegin(),
                                                   scope,
                                                   [&](const ColumnNameScope& nearer) {
                                                       return readsCte(nearer.columnSources, *source->cteTableKey);
                                                   });
                }
                return QualifierCteSource{source->cteTableKey, readByNearerFrom, source->alias};
            }
        }
        return QualifierCteSource{cteOfName(), false};
    }

    const ColumnSource* CodeGeneratorContext::qualifiedStarCteSource(std::string_view qualifier) const {
        const ColumnSource* source = sourceNamedBy(this->selectSourceTables, this->selectColumnSources, qualifier);
        return source && source->cteTableKey ? source : nullptr;
    }

    bool CodeGeneratorContext::registerFromSourceAlias(const FromTableClause& source,
                                                       TableAliasInfo info,
                                                       bool tableNameNamesAlias) {
        const std::string& alias = *source.alias;
        const bool aliasIsNew = sourcesAliasedAs(this->fromSourceAliases, alias).empty();
        if (aliasIsNew) {
            this->activeTableAliases[alias] = info;
        }
        if (tableNameNamesAlias) {
            this->activeTableAliases[source.tableName] = info;
        }
        this->fromSourceAliases.push_back(FromSourceAlias{&source, alias, std::move(info)});
        return aliasIsNew;
    }

    const TableAliasInfo* CodeGeneratorContext::fromSourceAlias(const FromTableClause& source) const {
        const auto sourceIt = std::find_if(this->fromSourceAliases.begin(),
                                           this->fromSourceAliases.end(),
                                           [&](const FromSourceAlias& sourceAlias) {
                                               return sourceAlias.source == &source;
                                           });
        return sourceIt != this->fromSourceAliases.end() ? &sourceIt->info : nullptr;
    }

    bool CodeGeneratorContext::qualifierIsAmbiguous(const QualifiedColumnRefNode& reference) const {
        const auto sources = sourcesAliasedAs(this->fromSourceAliases, reference.tableName);
        if (sources.size() < 2u) {
            return false;
        }
        const auto declaring = this->sourcesAnsweringFor(sources, reference.columnName).size();
        // A schema that knows none of the sources cannot tell which declares the column.
        const bool anySourceKnown = std::any_of(sources.begin(), sources.end(), [&](const TableAliasInfo* source) {
            return this->isSourceTableKnown(source->tableName);
        });
        return declaring > 1 || !anySourceKnown;
    }

    std::vector<const TableAliasInfo*>
    CodeGeneratorContext::sourcesAnsweringFor(const std::vector<const TableAliasInfo*>& sources,
                                              std::string_view columnName) const {
        std::vector<const TableAliasInfo*> declaring;
        std::copy_if(sources.begin(), sources.end(), std::back_inserter(declaring), [&](const TableAliasInfo* source) {
            return this->findStructColumn(source->baseStructName, columnName) != nullptr;
        });
        // SQLite reads a name of the row id as one only where no source declares a column so, and
        // from every source that has a row id: two of them make `u.rowid` ambiguous.
        if (declaring.empty() && isImplicitRowIdName(columnName)) {
            std::copy_if(sources.begin(),
                         sources.end(),
                         std::back_inserter(declaring),
                         [&](const TableAliasInfo* source) {
                             return this->sourceTableHasRowid(source->tableName);
                         });
        }
        return declaring;
    }

    bool CodeGeneratorContext::qualifiedSourcesLackColumn(const std::optional<std::vector<std::string>>& sourceTables,
                                                          const std::optional<std::vector<ColumnSource>>& columnSources,
                                                          const QualifiedColumnRefNode& reference) const {
        if (!sourceTables || !columnSources || sourceTables->size() != columnSources->size()) {
            return false;
        }
        const std::string key = normalizeSqlIdentifier(reference.tableName);
        bool namesSource = false;
        for (size_t sourceIndex = 0; sourceIndex < columnSources->size(); ++sourceIndex) {
            const ColumnSource& source = (*columnSources)[sourceIndex];
            const std::string& tableName = (*sourceTables)[sourceIndex];
            const std::string writtenName = source.sqlAlias      ? *source.sqlAlias
                                            : source.cteTableKey ? *source.cteTableKey
                                                                 : tableName;
            if (writtenName.empty() || normalizeSqlIdentifier(writtenName) != key) {
                continue;
            }
            namesSource = true;
            if (source.cteTableKey) {
                // A CTE has no row id, and answers only for the columns the batch names it.
                if (this->cteNamesColumn(*source.cteTableKey, reference.columnName) != false) {
                    return false;
                }
                continue;
            }
            if (tableName.empty() || !this->isSourceTableKnown(tableName) ||
                this->findSourceTableColumn(tableName, reference.columnName) ||
                (isImplicitRowIdName(reference.columnName) && this->sourceTableHasRowid(tableName))) {
                return false;
            }
        }
        return namesSource;
    }

    const std::string* CodeGeneratorContext::statementTableAliasStruct(std::string_view tableName) const {
        if (!this->statementTableAlias ||
            normalizeSqlIdentifier(tableName) != normalizeSqlIdentifier(this->statementTableAlias->alias) ||
            this->fromTableAliasToStructName.find(tableName) != this->fromTableAliasToStructName.end()) {
            return nullptr;
        }
        return &this->statementTableAlias->structName;
    }

    bool CodeGeneratorContext::statementTableReadUnaliased() const {
        if (!this->statementTableAlias) {
            return false;
        }
        auto readsUnaliased = [this](const std::optional<std::vector<ColumnSource>>& sources) {
            return sources && std::any_of(sources->begin(), sources->end(), [this](const ColumnSource& source) {
                       return source.structName == this->statementTableAlias->structName && !source.cteTableKey &&
                              (!source.alias || this->isWrittenWithoutAlias(*source.alias));
                   });
        };
        return readsUnaliased(this->selectColumnSources) || std::any_of(this->enclosingColumnNameScopes.begin(),
                                                                        this->enclosingColumnNameScopes.end(),
                                                                        [&](const ColumnNameScope& scope) {
                                                                            return readsUnaliased(scope.columnSources);
                                                                        });
    }

    const ColumnNameScope* CodeGeneratorContext::correlatedColumnNameScope(std::string_view columnName) const {
        if (this->enclosingColumnNameScopes.empty() || this->constraintColumnsTableIsBeingGenerated()) {
            return nullptr;
        }
        if (this->scopeDeclaresColumn(this->columnNameScope(), columnName) != false) {
            return nullptr;
        }
        // A result-column alias of the query at hand answers for the name before any enclosing
        // query does: `(SELECT uid AS a FROM u WHERE a > 1)` compares `uid`.
        if (this->selectResultColumnAliases.count(toLowerAscii(stripColumnAliasQuotes(columnName)))) {
            return nullptr;
        }
        // A query whose columns the batch does not say — one reading a CTE, say — is where the
        // name resolves only when no query around it declares it either: SQLite takes a statement
        // only where the name resolves somewhere. Two such queries leave it undecided.
        const ColumnNameScope* undecided = nullptr;
        for (auto scopeIterator = this->enclosingColumnNameScopes.rbegin();
             scopeIterator != this->enclosingColumnNameScopes.rend();
             ++scopeIterator) {
            const std::optional<bool> declares = this->scopeDeclaresColumn(*scopeIterator, columnName);
            if (declares == false) {
                continue;
            }
            if (undecided) {
                return nullptr;
            }
            if (declares == true) {
                return &*scopeIterator;
            }
            undecided = &*scopeIterator;
        }
        return undecided;
    }

    const ColumnNameScope*
    CodeGeneratorContext::qualifierEnclosingScope(const QualifiedColumnRefNode& reference) const {
        // The column of the enclosing query is generated in that query's names, which answer for
        // the qualifier themselves.
        if (this->enclosingColumnNameScopes.empty() || this->constraintColumnsTableIsBeingGenerated() ||
            this->generatingCorrelatedColumn) {
            return nullptr;
        }
        if (this->fromTableAliasToStructName.find(reference.tableName) != this->fromTableAliasToStructName.end()) {
            // A table the FROM at hand reads under an alias only reaches that source here for want
            // of a better name; SQLite looks the qualifier up in the queries around it first:
            // `users.a` of `FROM users WHERE EXISTS (SELECT 1 FROM users x WHERE x.a > users.a)`
            // is the enclosing row's.
            // So it does where the sources the qualifier names have no such column: `u.nick` of
            // `FROM orders AS U` is the enclosing `users AS u`'s.
            if (sourceNamedBy(this->selectSourceTables, this->selectColumnSources, reference.tableName) &&
                !this->qualifiedSourcesLackColumn(this->selectSourceTables, this->selectColumnSources, reference)) {
                return nullptr;
            }
            for (auto scope = this->enclosingColumnNameScopes.rbegin(); scope != this->enclosingColumnNameScopes.rend();
                 ++scope) {
                if (sourceNamedBy(scope->sourceTables, scope->columnSources, reference.tableName)) {
                    if (this->qualifiedSourcesLackColumn(scope->sourceTables, scope->columnSources, reference)) {
                        continue;
                    }
                    return &*scope;
                }
                // An UPDATE or a DELETE names the one table it changes, by its alias, or by that
                // table's name where it writes none: `users.a` of `DELETE FROM users WHERE EXISTS
                // (SELECT 1 FROM users x WHERE x.a = users.a)` is the row being deleted.
                if (!scope->sourceTables && this->statementTableName &&
                    normalizeSqlIdentifier(this->statementTableAlias ? this->statementTableAlias->alias
                                                                     : *this->statementTableName) ==
                        normalizeSqlIdentifier(reference.tableName)) {
                    return &*scope;
                }
            }
            return nullptr;
        }
        for (auto scope = this->enclosingColumnNameScopes.rbegin(); scope != this->enclosingColumnNameScopes.rend();
             ++scope) {
            if (this->qualifiedSourcesLackColumn(scope->sourceTables, scope->columnSources, reference)) {
                continue;
            }
            if (scope->fromTableAliasToStructName.find(reference.tableName) !=
                scope->fromTableAliasToStructName.end()) {
                // The alias of an UPDATE or a DELETE is the `statementTableAlias`, written the
                // way `statementTableAliasStruct` says.
                return scope->sourceTables ? &*scope : nullptr;
            }
        }
        return nullptr;
    }

    std::optional<std::string>
    CodeGeneratorContext::qualifierTableShadowedByNearerFrom(const QualifiedColumnRefNode& reference,
                                                             const ColumnNameScope& scope) const {
        auto writtenWithoutAlias = [](const std::vector<std::string>& written, const TableAliasInfo& alias) {
            return std::find(written.begin(), written.end(), alias.ormAliasType) != written.end();
        };
        // The row of an UPDATE or a DELETE is reached by its table's name only where no nearer
        // FROM names a source so.
        if (!scope.sourceTables) {
            return std::nullopt;
        }
        std::string tableStruct;
        std::string tableName;
        if (const auto aliasIt = scope.activeTableAliases.find(reference.tableName);
            aliasIt != scope.activeTableAliases.end()) {
            if (!writtenWithoutAlias(scope.sourcesWrittenWithoutAlias, aliasIt->second)) {
                return std::nullopt;
            }
            tableStruct = aliasIt->second.baseStructName;
            tableName = aliasIt->second.tableName;
        } else {
            tableStruct = scope.fromTableAliasToStructName.at(reference.tableName);
            tableName = reference.tableName;
        }
        auto readsPlain = [&](const std::optional<std::vector<ColumnSource>>& sources,
                              const std::vector<std::string>& written) {
            return sources && std::any_of(sources->begin(), sources->end(), [&](const ColumnSource& source) {
                       return !source.cteTableKey && source.structName == tableStruct &&
                              (!source.alias || writtenWithoutAlias(written, *source.alias));
                   });
        };
        const auto nearer = this->enclosingColumnNameScopes.begin() + (&scope - this->enclosingColumnNameScopes.data());
        if (readsPlain(this->selectColumnSources, this->sourcesWrittenWithoutAlias) ||
            std::any_of(nearer + 1, this->enclosingColumnNameScopes.end(), [&](const ColumnNameScope& between) {
                return readsPlain(between.columnSources, between.sourcesWrittenWithoutAlias);
            })) {
            return tableName;
        }
        return std::nullopt;
    }

    const AstNode* CodeGeneratorContext::resultColumnAliasExpression(std::string_view columnName) const {
        const auto aliasIterator =
            this->selectResultColumnAliases.find(toLowerAscii(stripColumnAliasQuotes(columnName)));
        if (aliasIterator == this->selectResultColumnAliases.end() ||
            this->scopeDeclaresColumn(this->columnNameScope(), columnName) != false) {
            return nullptr;
        }
        return aliasIterator->second;
    }

    std::optional<bool> CodeGeneratorContext::scopeDeclaresColumn(const ColumnNameScope& scope,
                                                                  std::string_view columnName) const {
        if (scope.implicitSingleSourceCteTypedef && !scope.sourceTables) {
            // A FROM of one CTE answers for the name when the batch names every column of the
            // CTE: one it does not name is the enclosing query's — `tid` of `(SELECT 1 FROM c
            // WHERE id = tid)` over `c AS (SELECT id FROM t)`.
            if (!scope.implicitCteFromTableKeyNorm) {
                return std::nullopt;
            }
            return this->cteNamesColumn(*scope.implicitCteFromTableKeyNorm, columnName);
        }
        std::vector<const std::vector<SourceTableColumn>*> sourceColumns;
        // A CTE carries the columns its definition names, so one the batch names every column of
        // answers for the name as a table does — and it has no row id.
        std::vector<std::string_view> cteKeys;
        if (scope.sourceTables) {
            for (size_t sourceIndex = 0; sourceIndex < scope.sourceTables->size(); ++sourceIndex) {
                const std::string& tableName = (*scope.sourceTables)[sourceIndex];
                if (tableName.empty() && scope.columnSources &&
                    scope.columnSources->size() == scope.sourceTables->size()) {
                    const std::optional<std::string>& cteKey = (*scope.columnSources)[sourceIndex].cteTableKey;
                    if (cteKey && this->cteNamesColumn(*cteKey, columnName).has_value()) {
                        cteKeys.push_back(*cteKey);
                        continue;
                    }
                }
                const auto tableIterator =
                    this->sourceTableColumnsByNormalizedName.find(normalizeSqlIdentifier(tableName));
                if (tableName.empty() || tableIterator == this->sourceTableColumnsByNormalizedName.end()) {
                    return std::nullopt;
                }
                sourceColumns.push_back(&tableIterator->second);
            }
        } else {
            // The statement reads the one table behind its struct; two tables of the batch read
            // into struct names differing only in case answer nothing, as in `findStructColumn`.
            const std::string structKey =
                toLowerAscii(scope.implicitSourceAlias ? scope.implicitSourceAlias->baseStructName : scope.structName);
            for (const auto& [tableKey, columns]: this->sourceTableColumnsByNormalizedName) {
                if (toLowerAscii(toStructName(tableKey)) == structKey) {
                    sourceColumns.push_back(&columns);
                }
            }
            if (sourceColumns.size() != 1u) {
                return std::nullopt;
            }
        }
        const std::string normalizedColumn = normalizeSqlIdentifier(columnName);
        for (const std::vector<SourceTableColumn>* columns: sourceColumns) {
            for (const SourceTableColumn& column: *columns) {
                if (normalizeSqlIdentifier(column.sqlName) == normalizedColumn) {
                    return true;
                }
            }
        }
        for (std::string_view cteKey: cteKeys) {
            if (this->cteDeclaresColumn(cteKey, columnName)) {
                return true;
            }
        }
        // Every table has a row id, which a name SQLite reads as one resolves to however few
        // columns the table declares.
        if (!sourceColumns.empty() && isImplicitRowIdName(columnName)) {
            return std::nullopt;
        }
        return false;
    }

    std::string CodeGeneratorContext::customFunctionArgType(const AstNode& argument) const {
        // The argument a COLLATE or a unary plus stands over is the one the call is handed.
        const AstNode& valueNode = generatedOperandNode(argument);
        if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode)) {
            // Schema type wins when the column belongs to a known CREATE TABLE in the batch.
            const std::string normalizedColumn = normalizeSqlIdentifier(columnRef->columnName);
            for (const auto& [tableKey, columns]: this->sourceTableColumnsByNormalizedName) {
                (void)tableKey;
                for (const SourceTableColumn& column: columns) {
                    if (normalizeSqlIdentifier(column.sqlName) == normalizedColumn) {
                        return column.cppType;
                    }
                }
            }
            const std::string cppName = toCppIdentifier(columnRef->columnName);
            const auto known = this->columnTypes.find(cppName);
            if (known != this->columnTypes.end()) {
                return known->second;
            }
            return this->syntheticColumnCppType(cppName);  // name heuristic (name → std::string, else int)
        }
        return this->inferTypeFromNode(valueNode);
    }

    void CodeGeneratorContext::registerColumn(const std::string& cppName, const std::string& cppType) {
        auto [it, inserted] = this->columnTypes.try_emplace(cppName, cppType);
        if (inserted || it->second == cppType) {
            return;
        }
        // `int` is also the field every reference to a column registers before anything is known
        // of it, so it gives way to whatever a use of the column infers. A `bool` gives way to a
        // type wider than that `int` in the same way: in `x = (a > 1) AND x = 3.5` the column holds
        // 3.5 as well.
        if (it->second == "int" || (it->second == "bool" && cppType != "int")) {
            it->second = cppType;
        }
    }

    void CodeGeneratorContext::registerPrefixColumn(const std::string& cppName, const std::string& cppType) {
        if (this->implicitSingleSourceCteTypedef) {
            return;
        }
        this->registerColumn(cppName, cppType);
    }

    std::string CodeGeneratorContext::inferTypeFromOperandBeside(BinaryOperator binaryOperator,
                                                                 const AstNode& otherOperand) const {
        std::string otherType = this->inferTypeFromNode(otherOperand);
        switch (binaryOperator) {
            case BinaryOperator::add:
            case BinaryOperator::subtract:
            case BinaryOperator::multiply:
            case BinaryOperator::divide:
            case BinaryOperator::modulo:
            case BinaryOperator::bitwiseAnd:
            case BinaryOperator::bitwiseOr:
            case BinaryOperator::shiftLeft:
            case BinaryOperator::shiftRight:
                // `amount * (status = 'paid')` multiplies the amount by the 0 or 1 of the
                // comparison, and `(a || b) * c` reads the text as a number: the column is the
                // number either way, not the `bool` or `std::string` the other operand is.
                if (otherType != "int" && otherType != "int64_t" && otherType != "double") {
                    return "int";
                }
                return otherType;
            default:
                return otherType;
        }
    }

    std::string CodeGeneratorContext::syntheticColumnCppType(std::string_view cppIdentifier) const {
        return defaultCppTypeForSyntheticColumn(cppIdentifier);
    }

    std::string CodeGeneratorContext::inferTypeFromNode(const AstNode& node) const {
        // A COLLATE picks a collating sequence for a comparison and leaves the value it is written
        // over alone, so the value — and the field that holds it — is the one under it.
        const AstNode& valueNode = generatedOperandNode(node);
        if (dynamic_cast<const StringLiteralNode*>(&valueNode))
            return "std::string";
        if (auto* integerLiteral = dynamic_cast<const IntegerLiteralNode*>(&valueNode)) {
            // An integer literal an int64 cannot hold is a REAL for SQLite, so is the column.
            if (integerLiteralExceedsInt64(integerLiteral->value)) {
                return "double";
            }
            // `int` stays the field for the small literal the comparison usually carries, but one
            // that only an int64 holds would be truncated by it, so it widens the field instead.
            return integerLiteralExceedsInt32(integerLiteral->value) ? "int64_t" : "int";
        }
        if (dynamic_cast<const RealLiteralNode*>(&valueNode))
            return "double";
        if (dynamic_cast<const BoolLiteralNode*>(&valueNode))
            return "bool";
        if (auto* unaryOperator = dynamic_cast<const UnaryOperatorNode*>(&valueNode)) {
            if (unaryOperator->unaryOperator == UnaryOperator::logicalNot) {
                // NOT answers with the 0 or 1 of a truth value whatever it negates, the `bool` a
                // view column holding it is given by `ViewFieldTypeInferrer`.
                return "bool";
            }
            if (unaryOperator->unaryOperator == UnaryOperator::bitwiseNot) {
                // `~` is a 64-bit complement in SQLite, and it takes a value out of the int32
                // range as readily as it brings one back in: `~2147483648` is -2147483649. The
                // field follows the operation rather than the operand, the way it already does
                // for a view column in `ViewFieldTypeInferrer`.
                return "int64_t";
            }
            if (unaryOperator->operand && (unaryOperator->unaryOperator == UnaryOperator::minus ||
                                           unaryOperator->unaryOperator == UnaryOperator::plus)) {
                // The signs standing in front of a literal belong to the value they spell with
                // it, so the width follows all of them together rather than the magnitude alone:
                // `0xFFFFFFFF80000000` is the -2147483648 an `int` holds, `-0xFFFFFFFF80000000`
                // is the 2147483648 it does not, and `-(-2147483648)` is that value again.
                std::size_t foldedSigns = 0;
                auto* signedLiteral =
                    dynamic_cast<const IntegerLiteralNode*>(withoutFoldedSigns(valueNode, foldedSigns));
                if (signedLiteral) {
                    // A value past the int64 range is a REAL for SQLite, whichever side of the
                    // range the signs leave it on.
                    if (isIntegerLiteralPastIntegerFieldRange(valueNode)) {
                        return "double";
                    }
                    return integerLiteralExceedsInt32(signedLiteral->value, foldedSigns % 2 != 0) ? "int64_t" : "int";
                }
                // A minus SQLite cannot fold into a literal — a COLLATE between the two stops
                // the folding — is a negation it computes over 64 bits while it runs the
                // statement, and that takes a value out of the int32 range as readily as a
                // folded sign does: `-(-2147483648 COLLATE BINARY)` is the 2147483648 an `int`
                // does not hold. Negating the int64 minimum leaves the integer range altogether,
                // the way the sign standing over a folded one already does. A plus SQLite's
                // parser drops, so it leaves the width of what stands under it alone.
                const std::string operandType = this->inferTypeFromNode(*unaryOperator->operand);
                if (unaryOperator->unaryOperator != UnaryOperator::minus) {
                    return operandType;
                }
                std::size_t negatedSigns = 0;
                auto* negatedLiteral = dynamic_cast<const IntegerLiteralNode*>(
                    withoutFoldedSigns(generatedOperandNode(*unaryOperator->operand), negatedSigns));
                if (negatedLiteral != nullptr && negatedSigns % 2 != 0 &&
                    integerLiteralExceedsInt64(negatedLiteral->value)) {
                    return "double";
                }
                return operandType == "int" ? "int64_t" : operandType;
            }
        }
        if (auto* nestedCase = dynamic_cast<const CaseNode*>(&valueNode)) {
            // A CASE standing in a branch of another one answers with a value of its own, so the
            // width of that branch is the width of everything the nested CASE can answer with.
            std::vector<const AstNode*> nestedResults;
            nestedResults.reserve(nestedCase->branches.size() + 1);
            for (const auto& branch: nestedCase->branches) {
                nestedResults.push_back(branch.result.get());
            }
            nestedResults.push_back(nestedCase->elseResult.get());
            return this->inferWidestTypeFromNodes(nestedResults);
        }
        if (auto* binaryOperator = dynamic_cast<const BinaryOperatorNode*>(&valueNode)) {
            // SQLite computes arithmetic and bit operations over 64-bit integers, so the result
            // leaves the int32 range even where both operands sit inside it: `2147483647 + 1` is
            // 2147483648. The same widening `ViewFieldTypeInferrer` applies to a view column.
            switch (binaryOperator->binaryOperator) {
                case BinaryOperator::concatenate:
                case BinaryOperator::jsonArrow:
                case BinaryOperator::jsonArrow2:
                    // `||` answers with TEXT whatever it joins — `SELECT typeof(1 || 2)` is text —
                    // and so do `->` and `->>` as `ViewFieldTypeInferrer` reads them, so the field
                    // compared against one is the `std::string` it holds rather than an `int`.
                    return "std::string";
                case BinaryOperator::add:
                case BinaryOperator::subtract:
                case BinaryOperator::multiply:
                case BinaryOperator::divide:
                case BinaryOperator::modulo: {
                    const std::string lhsType =
                        binaryOperator->lhs ? this->inferTypeFromNode(*binaryOperator->lhs) : std::string();
                    const std::string rhsType =
                        binaryOperator->rhs ? this->inferTypeFromNode(*binaryOperator->rhs) : std::string();
                    return lhsType == "double" || rhsType == "double" ? "double" : "int64_t";
                }
                case BinaryOperator::bitwiseAnd:
                case BinaryOperator::bitwiseOr:
                case BinaryOperator::shiftLeft:
                case BinaryOperator::shiftRight:
                    return "int64_t";
                default:
                    // Every other binary operator compares or combines truth values, and answers
                    // with the 0 or 1 SQLite spells TRUE and FALSE as: `SELECT 1 > 2` is 0.
                    return "bool";
            }
        }
        if (dynamic_cast<const IsNullNode*>(&valueNode) || dynamic_cast<const IsNotNullNode*>(&valueNode) ||
            dynamic_cast<const BetweenNode*>(&valueNode) || dynamic_cast<const InNode*>(&valueNode) ||
            dynamic_cast<const ExistsNode*>(&valueNode) || dynamic_cast<const LikeNode*>(&valueNode) ||
            dynamic_cast<const GlobNode*>(&valueNode) || dynamic_cast<const MatchNode*>(&valueNode)) {
            // The predicates answer with a truth value as well, the same set `ViewFieldTypeInferrer`
            // gives a view column `bool` for.
            return "bool";
        }
        return "int";
    }

    std::string CodeGeneratorContext::inferWidestTypeFromNodes(const std::vector<const AstNode*>& nodes) const {
        std::string widest;
        for (const AstNode* node: nodes) {
            if (!node) {
                continue;
            }
            const AstNode& valueNode = generatedOperandNode(*node);
            if (dynamic_cast<const NullLiteralNode*>(&valueNode)) {
                // A NULL has no storage class to widen by; the `as_optional` around the column
                // is what reads it back.
                continue;
            }
            std::string nodeType;
            if (const SourceTableColumn* column = this->findReferencedColumn(*node)) {
                // A reference to a column of the schema is read back as the field the generated
                // form names, which the schema types; `inferTypeFromNode` sees no more than a name
                // there and answers `int`. Over `CASE WHEN age > 1 THEN name ELSE NULL END` that
                // `int` was all `R` was folded from, and `case_<int>` over a TEXT column reads every
                // TEXT value back as 0, with no error at compile time or run time.
                nodeType = column->cppType;
            } else if (dynamic_cast<const BlobLiteralNode*>(&valueNode)) {
                // A blob literal is generated as the `std::vector<char>` a BLOB column is read as.
                nodeType = "std::vector<char>";
            } else {
                nodeType = this->inferTypeFromNode(*node);
            }
            widest = widest.empty() ? nodeType : widerInferredCppType(widest, nodeType);
        }
        return widest.empty() ? "int" : widest;
    }

    std::string CodeGeneratorContext::generatePrefix() const {
        if (this->columnTypes.empty()) {
            return "";
        }
        std::string result = "struct " + this->structName + " {\n";
        for (const auto& [name, type]: this->columnTypes) {
            result += "    " + type + " " + name + defaultInitializer(type) + ";\n";
        }
        result += "};";
        return result;
    }

    std::string CodeGeneratorContext::statementVariableName(std::string_view baseName) {
        const std::string base(baseName);
        auto resolved = this->statementVariableNames.find(base);
        if (resolved != this->statementVariableNames.end()) {
            return resolved->second;
        }
        const int use = ++this->batchVariableUses[base];
        std::string name = use == 1 ? base : base + std::to_string(use);
        this->statementVariableNames.emplace(base, name);
        return name;
    }

    void CodeGeneratorContext::registerCustomFunction(CustomFunctionUse use) {
        for (const auto& existing: this->customFunctions) {
            if (existing.structName == use.structName) {
                return;
            }
        }
        this->customFunctions.push_back(std::move(use));
    }

    void CodeGeneratorContext::recordFormWithoutDefaultConstructor(std::string form) {
        for (const auto& existing: this->formsWithoutDefaultConstructor) {
            if (existing == form) {
                return;
            }
        }
        this->formsWithoutDefaultConstructor.push_back(std::move(form));
    }

    void CodeGeneratorContext::recordComment(CodegenComment comment) {
        this->comments.push_back(std::move(comment));
    }

    void CodeGeneratorContext::recordEmittedTableType(std::string typeName) {
        if (typeName.empty()) {
            return;
        }
        if (this->generatingCorrelatedColumn) {
            this->recordCorrelatedTableType(std::move(typeName));
            return;
        }
        if (this->emittingMatchField) {
            this->recordHiddenTableType(std::move(typeName));
            return;
        }
        this->ownEmittedTableTypes.insert(typeName);
        this->ownVisibleEmittedTableTypes.insert(typeName);
        this->emittedTableTypes.insert(std::move(typeName));
    }

    void CodeGeneratorContext::recordHiddenTableType(std::string typeName) {
        if (typeName.empty()) {
            return;
        }
        this->ownEmittedTableTypes.insert(std::move(typeName));
    }

    void CodeGeneratorContext::recordCorrelatedTableType(std::string typeName) {
        if (typeName.empty() || this->emittingMatchField) {
            return;
        }
        this->rowIdReads.recordCorrelatedRead(typeName,
                                              this->queryLevels,
                                              this->generatingCorrelatedColumn ? this->queryLevel
                                                                               : this->statementQueryLevel);
        this->emittedTableTypes.insert(std::move(typeName));
    }

    size_t CodeGeneratorContext::commentMark() const {
        return this->comments.size();
    }

    GenerationMarks CodeGeneratorContext::mark() const {
        return GenerationMarks{this->commentMark(), this->placeholderMark()};
    }

    std::vector<CodegenComment> CodeGeneratorContext::commentsRecordedSince(size_t mark) const {
        // A take in between leaves fewer than `mark` behind: the statement the comments belong to
        // has carried them off already, so there is nothing left for this node to report.
        std::vector<CodegenComment> recorded;
        for (size_t index = mark; index < this->comments.size(); ++index) {
            appendUniqueComment(recorded, this->comments[index]);
        }
        return recorded;
    }

    std::vector<CodegenComment> CodeGeneratorContext::takeCommentsSince(size_t mark) {
        std::vector<CodegenComment> taken = this->commentsRecordedSince(mark);
        this->discardCommentsSince(mark);
        return taken;
    }

    void CodeGeneratorContext::discardCommentsSince(size_t mark) {
        if (mark < this->comments.size()) {
            this->comments.erase(this->comments.begin() + static_cast<std::ptrdiff_t>(mark), this->comments.end());
        }
    }

    void CodeGeneratorContext::recordPlaceholder(PlaceholderSlot slot) {
        this->generatedPlaceholders.push_back(slot);
    }

    size_t CodeGeneratorContext::placeholderMark() const {
        return this->generatedPlaceholders.size();
    }

    bool CodeGeneratorContext::placeheldSince(size_t mark) const {
        return mark < this->generatedPlaceholders.size();
    }

    bool CodeGeneratorContext::placeheldInExpressionSince(size_t mark) const {
        for (size_t index = mark; index < this->generatedPlaceholders.size(); ++index) {
            if (this->generatedPlaceholders[index] == PlaceholderSlot::expression) {
                return true;
            }
        }
        return false;
    }

    bool CodeGeneratorContext::placeheldAsStatementSince(size_t mark) const {
        for (size_t index = mark; index < this->generatedPlaceholders.size(); ++index) {
            if (this->generatedPlaceholders[index] == PlaceholderSlot::statement) {
                return true;
            }
        }
        return false;
    }

    void CodeGeneratorContext::discardPlaceholdersSince(size_t mark) {
        if (mark < this->generatedPlaceholders.size()) {
            this->generatedPlaceholders.erase(this->generatedPlaceholders.begin() + static_cast<std::ptrdiff_t>(mark),
                                              this->generatedPlaceholders.end());
        }
    }

    void CodeGeneratorContext::markUngeneratableTable(std::string_view tableName) {
        this->ungeneratableTables.insert(normalizeSqlIdentifier(tableName));
    }

    void CodeGeneratorContext::markUngeneratableView(std::string_view viewName) {
        this->markUngeneratableTable(viewName);
        this->ungeneratableViews.insert(normalizeSqlIdentifier(viewName));
    }

    void CodeGeneratorContext::markUngeneratableSchemaTable(std::string_view objectName) {
        this->ungeneratableTables.insert(normalizeSchemaObjectName(objectName));
    }

    void CodeGeneratorContext::markUngeneratableSchemaView(std::string_view objectName) {
        this->markUngeneratableSchemaTable(objectName);
        this->ungeneratableViews.insert(normalizeSchemaObjectName(objectName));
    }

    bool CodeGeneratorContext::isNameOutsideSchema(std::string_view name) const {
        if (!this->schemaObjectNames) {
            return false;
        }
        return this->schemaObjectNames->find(normalizeSqlIdentifier(name)) == this->schemaObjectNames->end();
    }

    std::string_view CodeGeneratorContext::referencedUngeneratableKind() const {
        for (const std::string& referencedName: this->referencedUngeneratableTables) {
            if (this->ungeneratableViews.find(referencedName) == this->ungeneratableViews.end()) {
                return "table";
            }
        }
        return "view";
    }

    bool CodeGeneratorContext::isUngeneratableTable(std::string_view tableName) const {
        return this->ungeneratableTables.find(normalizeSqlIdentifier(tableName)) != this->ungeneratableTables.end();
    }

    bool CodeGeneratorContext::isUngeneratableForeignKeyParent(std::string_view tableName) const {
        return this->isUngeneratableTable(tableName) ||
               this->virtualTableNames.find(normalizeSqlIdentifier(tableName)) != this->virtualTableNames.end();
    }

    std::string CodeGeneratorContext::structNameForTable(std::string_view tableName) {
        if (this->isUngeneratableTable(tableName)) {
            this->referencedUngeneratableTables.insert(normalizeSqlIdentifier(tableName));
        }
        return toStructName(tableName);
    }

    void CodeGeneratorContext::resetForGeneration() {
        this->accumulatedErrors.clear();
        this->storedExpression = false;
        this->storedHexLiteralsTooBig.clear();
        this->ddlSerializedExpression = false;
        this->ddlBlobLiterals.clear();
        this->ddlInfinityLiterals.clear();
        this->formsWithoutDefaultConstructor.clear();
        this->customFunctions.clear();
        this->comments.clear();
        this->generatedPlaceholders.clear();
        this->rowIdReads.clear();
    }

}  // namespace sqlite2orm
