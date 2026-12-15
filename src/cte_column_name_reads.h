#pragma once

#include <sqlite2orm/ast.h>

#include <set>
#include <string>
#include <string_view>

namespace sqlite2orm {

    /**
     *  Whether `statement` — a SELECT or a DML one, at any depth, in any of its clauses,
     *  its subqueries and the bodies of its CTEs — reads by name a column of CTE `cteName`
     *  named one of `columnKeys` (normalized names):
     *  `c."x + 1"` in `ORDER BY` of `SELECT c.id FROM t LEFT JOIN c ON c.id = t.a ORDER BY c."x + 1"`, or
     *  `"x + 1"` unqualified where a FROM reading the CTE is in scope. A FROM item naming a source of the
     *  same qualifier hides an outer one reading the CTE. Names compare the way SQLite matches them.
     */
    bool statementReadsCteColumnByName(const AstNode* statement,
                                       std::string_view cteName,
                                       const std::set<std::string>& columnKeys);

}  // namespace sqlite2orm
