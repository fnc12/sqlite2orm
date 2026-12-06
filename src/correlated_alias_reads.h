#pragma once

#include <sqlite2orm/ast.h>

#include <string_view>

namespace sqlite2orm {

    /**
     *  Whether a subquery of `select` — at any depth, in any of its clauses — reads a column of the
     *  source `select` aliases `alias` while a FROM between the two reads `tableName`, the table
     *  under that alias, as its plain table: `a.id` in `SELECT * FROM users a WHERE EXISTS (SELECT
     *  1 FROM users WHERE users.id = a.id + 1)`. Where `select` writes that source plain as well,
     *  the generated column names the nearer row, so such a source has to keep its alias. A FROM
     *  item reads its table plain where it has no alias, where it leads the FROM of a bare `*`, or
     *  where it is NATURAL joined: `get_all<T>()` and `natural_join<alias_b<T>>()` write no alias.
     *  A subquery whose FROM names a source `alias` itself hides the outer one from everything
     *  below it. Names compare the way SQLite matches them.
     */
    bool subqueryReadsAliasPastPlainTable(const SelectNode& select, std::string_view alias, std::string_view tableName);

}  // namespace sqlite2orm
