#pragma once

#include <sqlite2orm/ast.h>

#include <string_view>

namespace sqlite2orm {

    /**
     *  Whether `statement` — at any depth, in any of its clauses, its subqueries and the bodies of its
     *  CTEs — joins CTE `cteName` by the names of its columns: a SELECT whose FROM reads the CTE beside
     *  a `NATURAL` join or a join `USING (…)`, as `SELECT c.x FROM c NATURAL JOIN w` in `IN (…)` of a
     *  WHERE, or in the WHERE, SET, FROM, upsert and RETURNING of an INSERT, UPDATE or DELETE. Names
     *  compare the way SQLite matches them.
     */
    bool statementJoinsCteByColumnNames(const AstNode* statement, std::string_view cteName);

}  // namespace sqlite2orm
