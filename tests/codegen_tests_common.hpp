#pragma once

#include <sqlite2orm/codegen.h>

#include <catch2/catch_all.hpp>

#include <string>
#include <string_view>
#include <vector>

using namespace sqlite2orm;

namespace codegen_test_helpers {

    /**
     *  What a statement whose code would hold a placeholder standing in an expression slot warns
     *  instead of handing out a header that cannot be built.
     */
    inline const std::string kStatementNotGenerated =
        "a construct in this statement is not mapped to sqlite_orm, so the statement is not generated";

    /**
     *  Why a BLOB literal is left out of a clause sqlite_orm writes into the schema as text, as the
     *  middle of the warning: a site names the clause before it and what the clause becomes without
     *  the literal after it. The whole sentence is spelled out once in
     *  `codegen: CREATE INDEX over a BLOB literal is not generated`.
     */
    inline std::string kDdlBlobLiteralReason(std::string_view literal) {
        return std::string(literal) +
               ", a BLOB literal in a clause sqlite_orm writes into the schema as text: it prints a blob as the "
               "bytes themselves inside x'…' instead of as their hex digits, which SQLite reads as a different "
               "value where every byte of the blob is a hex digit and refuses as an unrecognized token where "
               "one is not";
    }

    /** What a column of NUMERIC affinity mapped to `double` is reported as; `typeName` as written. */
    inline std::string kNumericAffinityWarning(std::string_view columnName, std::string_view typeName) {
        return "column `" + std::string(columnName) + "` is declared " + std::string(typeName) +
               ", which SQLite gives NUMERIC affinity, and sqlite_orm has no member type it declares a NUMERIC "
               "column with: the column is mapped to double, so a table `sync_schema()` creates declares it REAL, "
               "and a whole number stored there is kept as a REAL (1 is stored as 1.0) where this column keeps an "
               "INTEGER. A table that already exists keeps its NUMERIC column — `sync_schema()` does not compare "
               "column types";
    }

    /**
     *  What a bare `*` over a join of a source whose columns the batch does not declare warns,
     *  anchored on the select it reads: the star stays and reads the leading source alone.
     */
    inline CodegenWarning joinStarWarning(SourceLocation location, size_t length) {
        return CodegenWarning{"`*` over a join reads a source whose columns the batch does not declare: get_all<T>() "
                              "and asterisk<T>() stand for the leading source alone, so the rows leave out the "
                              "columns of the sources joined to it",
                              location,
                              length};
    }

    std::string generate(std::string_view sql);
    CodeGenResult generateFull(std::string_view sql);
    /**
     *  Codegen of the last statement of a multi-statement batch, so that a DML statement is
     *  generated with the CREATE TABLE statements before it already known.
     */
    CodeGenResult generateLastOfBatch(std::string_view sql);
    CodeGenResult generateWithPolicy(std::string_view sql, const CodeGenPolicy& policy);
    /** Same as `generateWithPolicy`, but omits the `with_cte_style` decision point (matches alternative regeneration). */
    CodeGenResult generateWithPolicySuppressWithCteDp(std::string_view sql, const CodeGenPolicy& policy);
    std::string prefixFor(std::string_view sql);

    bool looksLikeMemberPointer(std::string_view code);

    DecisionPoint columnRefStyleDp(int id, std::string_view memberPointer);
    void appendColumnRefDps(std::vector<DecisionPoint>& out, int& nextId, std::string_view codeStr);

    DecisionPoint apiLevelStarSelectDp(int id, const std::string& structName, const std::string& trailingArgs);

    CodeGenResult expectedBinaryLeaf(std::string_view leftCode,
                                     std::string_view rightCode,
                                     std::string_view op,
                                     std::string_view funcName,
                                     int firstId = 1);

}  // namespace codegen_test_helpers

using namespace codegen_test_helpers;
