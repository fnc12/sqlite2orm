#pragma once

#include <sqlite2orm/token.h>

#include <cstddef>
#include <vector>

namespace sqlite2orm {

    /**
     *  The index SQLite binds each parameter of one statement at, worked out the way
     *  `sqlite3ExprAssignVarNumber()` does it, in the order the parameters are written: a `?NNN` is
     *  NNN and raises the highest index given so far to it when it is past it, a bare `?` is one
     *  past the highest index given so far, and a `:name`, `@name` or `$name` is the index that
     *  name was first given, or one past the highest one when it is met for the first time. So
     *  `?1, ?2, ?` binds the bare `?` at 3, `?5, ?` at 6 and `:a, ?` at 2, while `?, ?1` is one
     *  parameter written twice. The parser backtracks, so the numbering is done on the tokens of the
     *  statement before it is parsed rather than as its nodes are built.
     */
    class BindParameterNumbering {
      public:
        void reset(const std::vector<Token>& tokens);

        /** The index of the bind parameter at `tokenPosition`; 0 for a token that is not one. */
        int indexAt(size_t tokenPosition) const;

      private:
        std::vector<int> indexByTokenPosition;
    };

}  // namespace sqlite2orm
