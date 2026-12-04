#pragma once

#include <map>
#include <string>
#include <string_view>

namespace sqlite2orm {

    /**
     *  Orders SQL names the way SQLite matches them: by `normalizeSqlIdentifier`, so the quotes a
     *  name is written in and the case of its ASCII letters tell no two names apart. A source
     *  `FROM users AS 'u'` is the one `u.id`, `"u".id` and `U.id` all qualify — sqlite3 3.51.0
     *  takes every one of them — and a map keyed by the name as written finds none of them.
     */
    struct SqlIdentifierLess {
        using is_transparent = void;

        bool operator()(std::string_view left, std::string_view right) const;
    };

    /** A map keyed by an SQL name as it was written, looked up by any spelling of the same name. */
    template<class T>
    using SqlNameMap = std::map<std::string, T, SqlIdentifierLess>;

}  // namespace sqlite2orm
