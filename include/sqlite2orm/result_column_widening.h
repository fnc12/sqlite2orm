#pragma once

#include <string>
#include <vector>

namespace sqlite2orm {

    struct SelectNode;

    /**
     *  How a result column the caller reads back is widened past the type sqlite_orm gives its
     *  expression: `cast<int64_t>(...)` for a bitwise result sqlite_orm types `int`, then
     *  `as_optional(...)` for a value that can be NULL, in that order, the way the ordinary SELECT
     *  writes them. A compound SELECT settles this for all of its arms at once and hands it to
     *  each arm, one entry per result column position. `asOptionalArms` names the arms that wrap the
     *  column in `as_optional(...)` — every arm where they all come out as one type, only the arms
     *  of the common type where they do not. `asOptionalAsPlainSelect` leaves the
     *  `as_optional(...)` to each arm, which places it where a plain SELECT of that column would:
     *  the compound asks for that where every arm spells the column alike over the same sources,
     *  so every arm answers alike, and only an arm resolves the columns of its own FROM.
     *  `integerCastArms` names the arms that read the column through `cast<int64_t>(...)` on their
     *  own: a `rowid<T>()` beside an `int64_t` field, whose `long long` and `long` meet in no
     *  common `std::optional` or `std::tuple` row on Linux. `commonCastArms` names the arms that read
     *  the column through `cast<commonCastCppType>(...)`, the common arithmetic type of its arms: in a
     *  compound of several columns the `std::tuple` rows may meet only at a row that narrows the
     *  column (`a > 1, a UNION ALL -1, 5` reads the `-1` back as a `bool`), or nowhere, so the
     *  narrower arms are cast to the type of the widest one, the way `std::common_type` of the arms
     *  alone would read them. `nullCastArms` names the NULL arms of a column whose other arms are
     *  arithmetic, which read it through `cast<nullCastCppType>(nullptr)`, the `std::optional` of
     *  the type of the column: a `nullptr` converts to no number, so `1 UNION ALL NULL` has no
     *  common type as written, while `std::optional<int>` takes the `int` of the arm `1`. A NULL arm
     *  beside text is cast to `std::optional<std::string>` only where the rows of several columns
     *  cross (`'a', NULL UNION ALL NULL, 'b'`): a `nullptr` converts to text as it is.
     *  `ifnullArms` names the arms that read the column through `ifnull<ifnullCppType>(..., nullptr)`,
     *  the `std::optional` of the common type of the values of its arms: a call sqlite_orm types
     *  `std::unique_ptr` — `max(x)`, `sum(a)` — or a scalar subquery of one has a common type with no
     *  other arm (`max(x) UNION ALL a > 1`), and IFNULL with a NULL fallback keeps the value and its
     *  NULL and names the C++ type alone.
     */
    struct ResultColumnWidening {
        bool integerCast = false;
        std::vector<const SelectNode*> asOptionalArms;
        std::vector<const SelectNode*> integerCastArms;
        std::vector<const SelectNode*> commonCastArms;
        std::string commonCastCppType;
        std::vector<const SelectNode*> nullCastArms;
        std::string nullCastCppType;
        std::vector<const SelectNode*> ifnullArms;
        std::string ifnullCppType;
        bool asOptionalAsPlainSelect = false;

        bool operator==(const ResultColumnWidening&) const = default;
    };

}  // namespace sqlite2orm
