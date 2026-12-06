#pragma once

#include <cstddef>

namespace sqlite2orm {

    class CodeGeneratorContext;

    /**
     *  Opens a level of `RowIdReadLog` for the query being generated — a select, a subquery, an
     *  UPDATE or a DELETE — and stands the context in it: the level is the innermost of
     *  `queryLevels` and the one names are resolved in. The enclosing level is restored on the
     *  way out.
     */
    class QueryLevelScope {
      public:
        explicit QueryLevelScope(CodeGeneratorContext& context);
        ~QueryLevelScope();

        QueryLevelScope(const QueryLevelScope&) = delete;
        QueryLevelScope& operator=(const QueryLevelScope&) = delete;

        size_t level() const;

      private:
        CodeGeneratorContext& context;
        size_t savedQueryLevel;
    };

}  // namespace sqlite2orm
