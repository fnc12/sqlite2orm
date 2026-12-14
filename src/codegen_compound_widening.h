#pragma once

#include <sqlite2orm/ast.h>
#include <sqlite2orm/result_column_widening.h>

#include "codegen_utils.h"
#include "cte_body_literal_arms.h"

#include <optional>
#include <string>
#include <vector>

namespace sqlite2orm {

    class CodeGeneratorContext;

    /**
     *  The type a compound reads a literal arm back through: the C++ constant an `int`, a 64-bit
     *  integer, a REAL or TRUE and FALSE is generated as, and the `std::string` sqlite_orm reads a
     *  string literal back as; `std::nullopt` for every other arm, a NULL one included.
     */
    std::optional<std::string> literalArmCppType(const AstNode& expression);
    /**
     *  The type sqlite_orm gives a three-argument `iif`, the common type of the two values it picks
     *  between, as a compound arm reads it back: `iif(a > 0, (SELECT u.x FROM u WHERE u.id = a), 0)`
     *  is the `int64_t` of `U::x` beside the `int` of the `0`. `std::nullopt` for any other node,
     *  and where either value has no type named.
     */
    std::optional<std::string> iifResultCppType(const AstNode& expression,
                                                const ReferencedColumnResolver& resolveColumn,
                                                const CodeGeneratorContext& context);
    /**
     *  How the result columns of a compound SELECT are widened — `cast<int64_t>(...)`,
     *  `as_optional(...)` — the single home of that rule. One entry per result column position,
     *  each widening applied in the arms it names, an entry that widens nothing included:
     *  an arm handed entries knows the caller reads its result columns back, and reports what the
     *  ordinary SELECT reports about such a column. Empty where the arms do not line up as columns.
     *  sqlite_orm reads a compound back through `std::common_type` of the types its arms come out
     *  as, so a column is widened in every arm
     *  at once or in none: one `std::optional<double>` beside a plain `int` still reads the row
     *  optionally, but beside an `std::optional<int>` it has no common type at all, and the
     *  generated code stops compiling. That is why the widening the ordinary SELECT settles per
     *  result column is settled here for the whole statement.
     *
     *  A column is widened when some arm's expression needs it by the rule every result column
     *  follows (`selectResultNeedsAsOptional`) and every arm generates that column as the same C++
     *  type, which is what keeps that common type defined. Both are answered for each arm over its
     *  own FROM clause (`SelectScopeColumns`), since a call such as `coalesce(b, 1)` spells its
     *  result type from the columns it reads: `upper(b) FROM t UNION ALL upper(c) FROM u` is
     *  `std::string` in both arms and is widened in both, and so is a column reference, typed by
     *  the field it names over the FROM of its arm: `u.x FROM u UNION ALL u.x FROM t LEFT JOIN u`
     *  is `int64_t` in both arms, and the second answers NULL. Where nothing here can name the
     *  type — a column the arm does not resolve, a call sqlite_orm types as one of its arguments,
     *  a literal — every arm spelling the same expression over the same FROM clause is the same
     *  type by construction, whatever that type is, so `coalesce(a, b) UNION coalesce(a, b)` is
     *  widened like a plain `coalesce(a, b)` — by each arm, in the scope of its own FROM
     *  (`ResultColumnWidening::asOptionalAsPlainSelect`). Arms of different arithmetic types — `bool`,
     *  `int`, `int64_t`, `double`, a literal included — meet at the widest of them, and only the arms
     *  of that type are widened: `a > 1 UNION ALL 1` is read back as the `int` of the arm `1`, which
     *  moves to `std::optional<int>`, while the `bool` arm beside it still converts to that. Any
     *  other arm leaves the column as written, since widening one arm beside it is exactly what may
     *  have no common type. Arms of several columns are read back as `std::tuple` rows, which meet
     *  only where all of them convert to one row, so there the arms of that row are widened, the
     *  other arms converting to it without losing a value (`a > 1, a UNION ALL 1, 5` widens the
     *  `bool`, which takes the `1`). Where no arm is that row, or the row narrows a column
     *  (`a > 1, a UNION ALL -1, 5` reads the `-1` back as a `bool`), the narrower arms of an
     *  arithmetic column are cast to the widest type of its arms (`ResultColumnWidening::commonCastArms`),
     *  and the columns stay as written where even that leaves no common row.
     *  The `cast<int64_t>` a bitwise result column needs (`selectResultNeedsIntegerCast`) follows the
     *  same rule: it changes the C++ type of the arm, so it is placed only when every arm of the
     *  column is a bitwise operator, and then in all of them, which move from `int` to `int64_t`
     *  together. Arms disagreeing on how many columns they carry are left alone too: SQLite refuses
     *  such a compound outright ("SELECTs to the
     *  left and right of UNION do not have the same number of result columns"). An arm is typed over
     *  the columns it generates, with every star it keeps spelled out (`starSpelledOutResultColumns`):
     *  `u.* FROM t LEFT JOIN u UNION ALL * FROM u` widens `x` and `y` in both arms, which spell the
     *  stars out alike. Where no column is widened the stars stay, and so does a compound with a star
     *  over a source whose columns the batch does not declare.
     */
    std::vector<ResultColumnWidening> compoundSelectResultWidening(const CompoundSelectNode& compoundNode,
                                                                   const CodeGeneratorContext& context);
    /** What `cteDrivingNullColumns` answers. */
    struct CteDrivingNullColumns {
        /**
         *  The value type each column of a compound CTE body is read back as where its driving arm
         *  is a NULL, nullopt for every other column. sqlite_orm types a column of a CTE by the
         *  driving arm alone, so `WITH c AS (SELECT NULL AS v UNION ALL SELECT 'q')` read `nullptr`
         *  for the `std::nullptr_t` of `select(nullptr >>= c__v)` and lost the 'q' (card 757). The
         *  type is the one the values of the arms after it share, an `std::optional` taken by its
         *  value, or the widest of their arithmetic types; the driving arm reads the NULL as the
         *  `std::optional` of it. Empty where no column is so typed.
         */
        std::vector<std::optional<std::string>> cppTypes;
        /**
         *  The NULLs of the driving arm left `nullptr` although an arm after it gives that column a
         *  value: an arm whose value has no type named here, arms of no common type
         *  (`SELECT NULL UNION ALL SELECT a FROM t UNION ALL SELECT 'q'`). The column reads
         *  `nullptr` on every row (card 769).
         */
        std::vector<const AstNode*> untypedNulls;
    };
    /**
     *  The columns of a compound CTE body whose driving arm is a NULL. An arm after it is typed by
     *  the value SQLite computes there: `max(x)` over an INTEGER `x`, which sqlite_orm types an
     *  `std::unique_ptr`, is an `int64_t`, `coalesce(z, 'd')` over a TEXT `z` an `std::string`, a
     *  blob literal an `std::vector<char>`, and a column of an earlier CTE whose driving arm is a
     *  NULL so typed the type it is read back as (card 769).
     */
    CteDrivingNullColumns cteDrivingNullColumns(const CompoundSelectNode& compoundNode,
                                                const CodeGeneratorContext& context);
    /** What `cteDrivingWidenedColumns` answers. */
    struct CteDrivingWidenedColumns {
        /**
         *  The type the driving arm gives each column it computes as `ifnull<T>(expr, nullptr)`,
         *  nullopt for every other column. Empty where no column is so widened.
         */
        std::vector<std::optional<std::string>> cppTypes;
        /**
         *  The type a select reading the CTE reads back each column the driving arm gives as a
         *  column reference or a CAST, nullopt for every other column. Both give the column of the
         *  CTE an affinity, which IFNULL would drop (`CAST(a AS INTEGER) UNION ALL SELECT 2.5`
         *  answers `v = '7'` for the 7 only with it), and sqlite_orm types `column<cte_0>(&T::id)`
         *  by the member it names whatever the body gives: the driving arm is left as written and
         *  the select reading the column widens it instead (card 771). Empty where no column is so
         *  widened.
         */
        std::vector<std::optional<std::string>> readBackCppTypes;
        /**
         *  The literals of the arms after a driving arm that gives its column a numeric or TEXT
         *  affinity — a column reference or a CAST of an arithmetic or text type — in the form that
         *  keeps it there.
         */
        CteBodyLiteralArms literalArms;
    };
    /**
     *  The type each column of a compound CTE body is read back as where its driving arm computes
     *  it as a narrower arithmetic type than an arm after it. sqlite_orm types a column of a CTE by
     *  the driving arm alone, so `WITH c AS (SELECT a > 1 AS v FROM t UNION SELECT 2 FROM t)` read
     *  the 2 back as the `true` of the `bool` comparison, and `SELECT 1 AS v UNION SELECT a + 0.5`
     *  the 7.5 as the 7 of the `int` literal (card 753), and `SELECT id AS v UNION ALL SELECT 2.5`
     *  the 2.5 as the 2 of the INTEGER `id` (card 771). The type is the widest of the arithmetic
     *  types of the arms, the `std::optional` of it where the driving arm is one. A NULL there is
     *  left alone (`cteDrivingNullColumns`), and so is every column where an arm has no type
     *  named or the arms no arithmetic type.
     */
    CteDrivingWidenedColumns cteDrivingWidenedColumns(const CompoundSelectNode& compoundNode,
                                                      const CodeGeneratorContext& context);
    /**
     *  The type `CodeGeneratorContext::cteColumnReadBackCppTypes` holds for the column of a CTE
     *  `column` reads, resolved the way the emitter writes it `column<cte_0>(…)`; nullopt for any
     *  other node.
     */
    std::optional<std::string> cteColumnReadBackCppType(const CodeGeneratorContext& context, const AstNode& column);
    /**
     *  The T of the `ifnull<T>(column, nullptr)` a result column the caller reads back is
     *  generated as where it reads a column of a CTE `cteColumnReadBackCppType` types, with the
     *  comment saying so recorded; nullopt for any other column. IFNULL with a NULL fallback keeps
     *  the value and its NULL, and is written only where the row is read, so the CTE keeps the
     *  affinity of its column (card 771).
     */
    std::optional<std::string> resultColumnReadBackCppType(CodeGeneratorContext& context, const AstNode& column);

}  // namespace sqlite2orm
