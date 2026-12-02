#pragma once

#include <sqlite2orm/ast_base.h>

namespace sqlite2orm {

    /** Whether a constant expression gives NULL, as far as `constantNullness` can tell. */
    enum class ConstantNullness {
        null,
        notNull,
        unknown,
    };

    /**
     *  What `expression` gives as to NULL, folded the way SQLite evaluates it: a literal is NULL or
     *  not by its kind, a CAST, a COLLATE and a unary operator keep the NULL of their operand, and a
     *  binary operator other than AND, OR and the IS family gives NULL when either operand does and
     *  not otherwise — save `/` and `%`, which give NULL for a zero divisor, and `+`, `-` and `*`,
     *  which give NULL for a NaN, as `1e999 * 0` and `'1e999' * 0` do: they give no NULL only over
     *  numbers, TRUE and FALSE whose result is told to stay far from an infinity. IS, IS NOT, ISNULL
     *  and NOTNULL never give NULL. AND and OR give NULL or not only when both operands agree, as
     *  `NULL AND 0` is 0. Everything else — a function, CASE, a subquery, a column — is `unknown`.
     *  Checked against sqlite3 3.51.0.
     */
    ConstantNullness constantNullness(const AstNode& expression);

}  // namespace sqlite2orm
