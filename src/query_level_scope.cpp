#include "query_level_scope.h"
#include "codegen_context.h"

namespace sqlite2orm {

    QueryLevelScope::QueryLevelScope(CodeGeneratorContext& context) :
        context(context), savedQueryLevel(context.queryLevel) {
        this->context.queryLevel = this->context.rowIdReads.openLevel();
        this->context.queryLevels.push_back(this->context.queryLevel);
    }

    QueryLevelScope::~QueryLevelScope() {
        this->context.queryLevels.pop_back();
        this->context.queryLevel = this->savedQueryLevel;
    }

    size_t QueryLevelScope::level() const {
        return this->context.queryLevels.back();
    }

}  // namespace sqlite2orm
