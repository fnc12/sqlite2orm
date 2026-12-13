#include "select_scope_columns.h"

#include "codegen_context.h"

#include <utility>

namespace sqlite2orm {

    SelectScopeColumns::SelectScopeColumns(const SelectNode& selectNode,
                                           const CodeGeneratorContext& context,
                                           ReferencedColumnResolver enclosingResolver,
                                           NullExtendedReference enclosingNullExtension) :
        context(context), enclosingResolver(std::move(enclosingResolver)),
        enclosingNullExtension(std::move(enclosingNullExtension)),
        columnNameScope{{}, {}, {}, {}, std::vector<std::string>(), std::vector<ColumnSource>()} {
        bool firstItem = true;
        for (const FromClauseItem& fromItem: selectNode.fromClause) {
            // A derived table and a table-valued function name no table of the schema, and a CTE
            // is read back through the typedef `column<cte_0>(…)` names rather than through a
            // field of a source struct, so none of the three answers a column here.
            const bool named = !fromItem.table.derivedSelect && fromItem.table.tableFunctionArgs.empty();
            const std::string sourceName = named ? stripIdentifierQuotes(fromItem.table.tableName) : std::string();
            const std::string sourceKey = normalizeSqlIdentifier(sourceName);
            const bool cte =
                named && context.activeCteTypedefByTableKey.find(sourceKey) != context.activeCteTypedefByTableKey.end();
            const bool opaque = !named || cte;
            // The parser knows no RIGHT or FULL join, so a LEFT JOIN null-extends the source it
            // brings in and nothing before it.
            const bool nullExtended = fromItem.leadingJoin == JoinKind::leftJoin ||
                                      fromItem.leadingJoin == JoinKind::leftOuterJoin ||
                                      fromItem.leadingJoin == JoinKind::naturalLeftJoin;
            const std::string qualifierName =
                fromItem.table.alias ? normalizeSqlIdentifier(*fromItem.table.alias) : sourceKey;
            if (!qualifierName.empty()) {
                this->qualifierNames.insert(qualifierName);
                if (nullExtended) {
                    this->nullExtendedQualifierNames.insert(qualifierName);
                }
            }
            if (fromItem.table.alias) {
                const std::string aliasKey = normalizeSqlIdentifier(*fromItem.table.alias);
                if (opaque) {
                    this->opaqueNames.insert(aliasKey);
                } else {
                    this->sourceByAlias[aliasKey] = sourceName;
                }
            }
            this->columnNameScope.sourceTables->push_back(opaque ? std::string() : sourceName);
            // `scopeDeclaresColumn` reads the columns of a CTE by its key.
            this->columnNameScope.columnSources->push_back(
                ColumnSource{{}, std::nullopt, cte ? std::optional<std::string>(sourceKey) : std::nullopt});
            if (cte) {
                this->cteSources.push_back(sourceKey);
                if (nullExtended) {
                    this->nullExtendedCteSources.insert(sourceKey);
                }
                this->cteByQualifier[qualifierName] = sourceKey;
            }
            if (opaque) {
                if (!sourceKey.empty()) {
                    this->opaqueNames.insert(sourceKey);
                }
            } else {
                this->sources.push_back(sourceName);
                this->sourcesNullExtended.push_back(nullExtended);
                if (firstItem) {
                    this->implicitSource = sourceName;
                    this->implicitSourceAlias = fromItem.table.alias;
                }
            }
            firstItem = false;
        }
    }

    const SourceTableColumn* SelectScopeColumns::findQualified(std::string_view tableOrAlias,
                                                               std::string_view columnName) const {
        const std::string key = normalizeSqlIdentifier(tableOrAlias);
        if (const auto cteIterator = this->cteByQualifier.find(key); cteIterator != this->cteByQualifier.end()) {
            return this->context.nullExtendedCteColumn(cteIterator->second, columnName);
        }
        if (this->opaqueNames.find(key) != this->opaqueNames.end()) {
            return nullptr;
        }
        const auto aliasIterator = this->sourceByAlias.find(key);
        const std::string_view sourceName =
            aliasIterator != this->sourceByAlias.end() ? std::string_view(aliasIterator->second) : tableOrAlias;
        return this->context.findSourceTableColumn(sourceName, columnName);
    }

    const SourceTableColumn* SelectScopeColumns::findUnqualified(std::string_view columnName) const {
        for (const std::string& sourceName: this->sources) {
            if (const SourceTableColumn* column = this->context.findSourceTableColumn(sourceName, columnName)) {
                return column;
            }
        }
        return nullptr;
    }

    const SourceTableColumn* SelectScopeColumns::resolve(const AstNode& node) const {
        // A COLLATE or a unary plus generates its operand and nothing else, so the reference the
        // value is read back through is the one under them.
        const AstNode& valueNode = generatedOperandNode(node);
        if (auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode)) {
            // A qualifier this FROM names no source by is a correlated reference, read over the
            // query around this one: in `SELECT (SELECT c.y FROM w) FROM c` the `c.y` is the column
            // of the outer CTE, which only the enclosing scope knows to be null-extended.
            if (this->enclosingResolver && this->qualifierNames.find(normalizeSqlIdentifier(qualifiedRef->tableName)) ==
                                               this->qualifierNames.end()) {
                return this->enclosingResolver(node);
            }
            if (const SourceTableColumn* column =
                    this->findQualified(qualifiedRef->tableName, qualifiedRef->columnName)) {
                return column;
            }
            if (const SourceTableColumn* cteColumn = this->nullExtendedCteSourceColumn(node)) {
                return cteColumn;
            }
            return this->aliasRowIdColumn(qualifiedRef->tableName, qualifiedRef->columnName);
        }
        if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode)) {
            if (this->enclosingResolver &&
                this->context.scopeDeclaresColumn(this->columnNameScope, columnRef->columnName) == false) {
                return this->enclosingResolver(node);
            }
            const SourceTableColumn* declared = nullptr;
            for (const std::string& sourceName: this->sources) {
                if (const SourceTableColumn* column =
                        this->context.findSourceTableColumn(sourceName, columnRef->columnName)) {
                    if (declared) {
                        declared = nullptr;
                        break;
                    }
                    declared = column;
                }
            }
            if (declared) {
                return declared;
            }
            if (const SourceTableColumn* cteColumn = this->nullExtendedCteColumn(columnRef->columnName)) {
                return cteColumn;
            }
            if (const SourceTableColumn* cteColumn = this->nullExtendedCteSourceColumn(node)) {
                return cteColumn;
            }
            if (!this->implicitSource) {
                return nullptr;
            }
            if (const SourceTableColumn* column =
                    this->context.findSourceTableColumn(*this->implicitSource, columnRef->columnName)) {
                return column;
            }
            return this->implicitSourceAlias ? this->aliasRowIdColumn(*this->implicitSourceAlias, columnRef->columnName)
                                             : nullptr;
        }
        return nullptr;
    }

    const SourceTableColumn* SelectScopeColumns::aliasRowIdColumn(std::string_view alias,
                                                                  std::string_view columnName) const {
        const auto aliasIterator = this->sourceByAlias.find(normalizeSqlIdentifier(alias));
        if (aliasIterator == this->sourceByAlias.end() ||
            !this->context.columnIsImplicitRowId(aliasIterator->second, columnName)) {
            return nullptr;
        }
        return this->context.sourceTableRowidAlias(aliasIterator->second);
    }

    bool SelectScopeColumns::readsNullExtendedRow(const AstNode& node) const {
        const AstNode& valueNode = generatedOperandNode(node);
        if (auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode)) {
            const std::string key = normalizeSqlIdentifier(qualifiedRef->tableName);
            if (this->qualifierNames.find(key) == this->qualifierNames.end()) {
                return this->enclosingNullExtension && this->enclosingNullExtension(node);
            }
            if (const auto cteIterator = this->cteByQualifier.find(key);
                cteIterator != this->cteByQualifier.end() &&
                this->context.nullExtendedCteColumn(cteIterator->second, qualifiedRef->columnName)) {
                return true;
            }
            return this->nullExtendedQualifierNames.find(key) != this->nullExtendedQualifierNames.end();
        }
        if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode)) {
            if (this->enclosingResolver &&
                this->context.scopeDeclaresColumn(this->columnNameScope, columnRef->columnName) == false) {
                return this->enclosingNullExtension && this->enclosingNullExtension(node);
            }
            std::optional<bool> declaredNullExtended;
            for (size_t sourceIndex = 0; sourceIndex < this->sources.size(); ++sourceIndex) {
                if (this->context.findSourceTableColumn(this->sources[sourceIndex], columnRef->columnName)) {
                    if (declaredNullExtended) {
                        return false;
                    }
                    declaredNullExtended = this->sourcesNullExtended[sourceIndex];
                }
            }
            if (!declaredNullExtended &&
                (this->nullExtendedCteColumn(columnRef->columnName) || this->nullExtendedCteSourceColumn(node))) {
                return true;
            }
            return declaredNullExtended.value_or(false);
        }
        return false;
    }

    const SourceTableColumn* SelectScopeColumns::nullExtendedCteColumn(std::string_view columnName) const {
        for (const std::string& cteKey: this->cteSources) {
            if (const SourceTableColumn* column = this->context.nullExtendedCteColumn(cteKey, columnName)) {
                return column;
            }
        }
        return nullptr;
    }

    const SourceTableColumn* SelectScopeColumns::nullExtendedCteSourceColumn(const AstNode& node) const {
        if (this->nullExtendedCteSources.empty()) {
            return nullptr;
        }
        return this->cteSourceColumn(node, true);
    }

    const SourceTableColumn* SelectScopeColumns::cteSourceColumn(const AstNode& node) const {
        return this->cteSourceColumn(node, false);
    }

    const SourceTableColumn* SelectScopeColumns::cteSourceColumn(const AstNode& node, bool nullExtendedOnly) const {
        if (this->cteSources.empty()) {
            return nullptr;
        }
        const AstNode& valueNode = generatedOperandNode(node);
        if (auto* qualifiedRef = dynamic_cast<const QualifiedColumnRefNode*>(&valueNode)) {
            const auto cteIterator = this->cteByQualifier.find(normalizeSqlIdentifier(qualifiedRef->tableName));
            if (cteIterator == this->cteByQualifier.end() ||
                (nullExtendedOnly && !this->nullExtendedCteSources.contains(cteIterator->second))) {
                return nullptr;
            }
            return this->context.cteColumnField(cteIterator->second, qualifiedRef->columnName);
        }
        if (auto* columnRef = dynamic_cast<const ColumnRefNode*>(&valueNode)) {
            // A name a schema table of this FROM declares, or the query around this one, is read
            // there and not off the CTE; several CTEs naming it is the error SQLite answers.
            if (this->findUnqualified(columnRef->columnName) ||
                (this->enclosingResolver &&
                 this->context.scopeDeclaresColumn(this->columnNameScope, columnRef->columnName) == false)) {
                return nullptr;
            }
            const SourceTableColumn* field = nullptr;
            for (const std::string& cteKey: this->cteSources) {
                if (this->context.cteNamesColumn(cteKey, columnRef->columnName).value_or(false)) {
                    if (field || (nullExtendedOnly && !this->nullExtendedCteSources.contains(cteKey))) {
                        return nullptr;
                    }
                    field = this->context.cteColumnField(cteKey, columnRef->columnName);
                    if (!field) {
                        return nullptr;
                    }
                }
            }
            return field;
        }
        return nullptr;
    }

    bool SelectScopeColumns::readsAsStringLiteral(std::string_view columnName) const {
        if (columnName.size() < 2 || columnName.front() != '"' || columnName.back() != '"') {
            return false;
        }
        if (this->enclosingResolver) {
            return false;
        }
        return this->context.scopeDeclaresColumn(this->columnNameScope, columnName) == false;
    }

    const std::vector<std::string>& SelectScopeColumns::sourceNames() const {
        return this->sources;
    }

    bool SelectScopeColumns::sourceReadsNullExtendedRow(size_t sourceIndex) const {
        return this->sourcesNullExtended.at(sourceIndex);
    }

    bool SelectScopeColumns::qualifierReadsNullExtendedRow(std::string_view qualifier) const {
        return this->nullExtendedQualifierNames.contains(normalizeSqlIdentifier(qualifier));
    }

    std::string_view SelectScopeColumns::sourceForAlias(std::string_view alias) const {
        const auto aliasIterator = this->sourceByAlias.find(normalizeSqlIdentifier(alias));
        return aliasIterator != this->sourceByAlias.end() ? std::string_view(aliasIterator->second) : alias;
    }

    ReferencedColumnResolver SelectScopeColumns::resolver() const {
        return [this](const AstNode& node) {
            return this->resolve(node);
        };
    }

    ReferencedColumnResolver SelectScopeColumns::fieldResolver() const {
        return [this](const AstNode& node) {
            if (const SourceTableColumn* column = this->resolve(node)) {
                return column;
            }
            return this->cteSourceColumn(node);
        };
    }

    NullExtendedReference SelectScopeColumns::nullExtension() const {
        return [this](const AstNode& node) {
            return this->readsNullExtendedRow(node);
        };
    }

}  // namespace sqlite2orm
