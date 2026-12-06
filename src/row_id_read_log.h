#pragma once

#include <sqlite2orm/ast.h>
#include <sqlite2orm/codegen_result.h>

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace sqlite2orm {

    /**
     *  What a statement's plain-table row ids end up reading, gathered while the statement is
     *  generated and answered once it is. sqlite_orm has no row id of a table alias, so the row id
     *  of an aliased source with no rowid alias is written as `rowid<T>()` of the plain table, and
     *  SQLite resolves that to the nearest query, from the one it is written in outward, whose FROM
     *  reads the plain table — which need not be the query reading the alias, nor any query at all.
     *  The FROM of a query is final only once all of it is generated, a subquery's being as late as
     *  the rest of the query it is written in, so the warning about such a row id is put together
     *  here at the end of the statement rather than where the row id is written.
     *
     *  The same table the FROM gets for such a row id is what a reference of a subquery to the
     *  plain table of an enclosing query resolves to in its place, so those references are kept too.
     *
     *  Every query of the statement — a select, a subquery, an UPDATE or a DELETE — is a level with
     *  an id of its own (`QueryLevelScope`), and a reference keeps the levels it is written in, the
     *  innermost last, and the level it means.
     */
    class RowIdReadLog {
      public:
        /** A row id of an aliased source written as the row id of the plain table behind it. */
        struct AliasRowId {
            const AstNode* reference = nullptr;
            SourceSpan sourceSpan;
            /** The reference as the SQL wrote it — `u.rowid`, `oid`. */
            std::string written;
            /** `rowid<Users>()`. */
            std::string code;
            std::string structName;
            /** The plain table as SQL names it, quotes stripped. */
            std::string tableName;
            std::vector<size_t> levels;
            size_t intendedLevel = 0;
        };

        /** A new level id, never 0: 0 stands for no level at all. */
        size_t openLevel();

        /**
         *  The recordsets the FROM of `level` reads, as sqlite_orm writes it — written out or
         *  inferred. A plain table is one of them by its struct name.
         */
        void recordLevelSources(size_t level, std::set<std::string> recordsets);

        /** A later record of the same reference replaces the earlier one: the code it was is gone. */
        void recordAliasRowId(AliasRowId read);

        /** A plain-table recordset named by a reference of `levels.back()` to `intendedLevel`. */
        void recordCorrelatedRead(std::string structName, std::vector<size_t> levels, size_t intendedLevel);

        /** The warnings of the statement, the log left empty for the next one. */
        std::vector<CodegenWarning> takeWarnings();

        void clear();

      private:
        struct CorrelatedRead {
            std::string structName;
            std::vector<size_t> levels;
            size_t intendedLevel = 0;
        };

        /** The index into `levels` of the innermost level whose FROM reads `structName`. */
        std::optional<size_t> boundLevelIndex(const std::string& structName, const std::vector<size_t>& levels) const;
        bool capturesCorrelatedRead(const AliasRowId& pin) const;

        size_t lastLevel = 0;
        std::map<size_t, std::set<std::string>> levelSources;
        std::vector<AliasRowId> aliasRowIds;
        std::vector<CorrelatedRead> correlatedReads;
    };

}  // namespace sqlite2orm
