#pragma once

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
     *  common `std::optional` or `std::tuple` row on Linux.
     */
    struct ResultColumnWidening {
        bool integerCast = false;
        std::vector<const SelectNode*> asOptionalArms;
        std::vector<const SelectNode*> integerCastArms;
        bool asOptionalAsPlainSelect = false;

        bool operator==(const ResultColumnWidening&) const = default;
    };

}  // namespace sqlite2orm
