#pragma once

#include <sqlite2orm/ast.h>

#include <map>
#include <set>
#include <string>

namespace sqlite2orm {

    /**
     *  The literals of the arms after a driving arm of a compound CTE body that gives its column an
     *  affinity — a column reference or a CAST — each with the form that keeps that affinity.
     *
     *  sqlite_orm binds a literal, and sqlite3 3.45 and later answer the affinity of a column of a
     *  compound by the driving arm and the kinds of value the arms after it may hold: a bound
     *  parameter may hold text, which takes a numeric affinity away, and a numeric value takes a
     *  TEXT affinity away. The literal SQLite reads in its place says what it holds, so
     *  `CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5` answered `v = '7'` with no row
     *  (card 772). The form standing in for the literal has no affinity of its own either: a WHERE
     *  over the CTE compares the value of each arm with the affinity of that arm, so `SELECT 3`
     *  matches no `v = '3'`, and a CAST that gives the 3 an affinity would match it. A TEXT column
     *  loses its affinity to a bound string or NULL the same way: `CAST(a AS TEXT) AS v FROM t
     *  UNION ALL SELECT '7'` answered `v = 7` with no row (card 778); a numeric literal takes it
     *  away in SQLite as well and stays bound.
     */
    struct CteBodyLiteralArms {
        /**
         *  A number or a boolean, generated as `c(literal) + 0`: an arithmetic result holds a number
         *  and has no affinity, and adding 0 keeps the value as it is, an integer past 2^53
         *  included. sqlite_orm types it `double`, which no reader of the CTE sees: the columns of a
         *  CTE are typed by its driving arm.
         */
        std::set<const AstNode*> arithmetic;
        /**
         *  A string after a TEXT column, generated as `c(literal) || ""`: a concatenation holds
         *  text, which a TEXT affinity keeps, and has no affinity, like the literal.
         */
        std::set<const AstNode*> strings;
        /**
         *  A NULL, generated as `cast<T>(nullptr)` with T the type of the driving arm, `std::string`
         *  after a TEXT column: a CAST holds the kind of value it names, and its affinity changes no
         *  comparison with a NULL.
         */
        std::map<const AstNode*, std::string> nullCasts;
        /**
         *  A blob, which keeps a numeric affinity in SQLite and has no form in sqlite_orm that
         *  does: a CAST and an arithmetic result both turn it into a number. Generated as written,
         *  with a warning.
         */
        std::set<const AstNode*> blobs;
        /**
         *  A blob after a TEXT column, which the literal keeps as well and every form but the literal
         *  takes away: a CAST AS BLOB may hold a number, a concatenation turns the blob into text.
         *  Generated as written, with a warning.
         */
        std::set<const AstNode*> textBlobs;

        bool empty() const {
            return this->arithmetic.empty() && this->strings.empty() && this->nullCasts.empty() &&
                   this->blobs.empty() && this->textBlobs.empty();
        }
    };

}  // namespace sqlite2orm
