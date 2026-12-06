#include "correlated_column_scope.h"

#include <utility>

namespace sqlite2orm {

    CorrelatedColumnScope::CorrelatedColumnScope(CodeGeneratorContext& context, ColumnNameScope enclosingScope) :
        context(context), saved(std::move(enclosingScope)),
        savedGeneratingCorrelatedColumn(std::exchange(context.generatingCorrelatedColumn, true)) {
        this->exchange(this->saved);
    }

    CorrelatedColumnScope::~CorrelatedColumnScope() {
        this->exchange(this->saved);
        this->context.generatingCorrelatedColumn = this->savedGeneratingCorrelatedColumn;
    }

    void CorrelatedColumnScope::exchange(ColumnNameScope& scope) {
        std::swap(this->context.structName, scope.structName);
        std::swap(this->context.implicitSourceAlias, scope.implicitSourceAlias);
        std::swap(this->context.implicitSingleSourceCteTypedef, scope.implicitSingleSourceCteTypedef);
        std::swap(this->context.implicitCteFromTableKeyNorm, scope.implicitCteFromTableKeyNorm);
        std::swap(this->context.selectSourceTables, scope.sourceTables);
        std::swap(this->context.selectColumnSources, scope.columnSources);
        std::swap(this->context.fromTableAliasToStructName, scope.fromTableAliasToStructName);
        std::swap(this->context.activeTableAliases, scope.activeTableAliases);
        std::swap(this->context.fromSourceAliases, scope.fromSourceAliases);
        std::swap(this->context.sourcesWrittenWithoutAlias, scope.sourcesWrittenWithoutAlias);
        std::swap(this->context.queryLevel, scope.queryLevel);
    }

}  // namespace sqlite2orm
