#!/bin/sh
# A statement holding REGEXP is left out with a warning, not cut at REGEXP: the parser used to stop
# there and print `where(&T::a)` — a different query — next to the parse error. The same holds for
# `-e` and for a view stored in a schema read with `--db`, with or without `--json`. A postfix
# keyword with nothing after it is a parse error, and a parse error prints no code at all.
set -e

cli="$1"
sqlite3="$2"

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

"$cli" -e "CREATE TABLE t(a INTEGER); SELECT a FROM t WHERE a REGEXP 'x';" > "$dir/e.txt" 2> "$dir/e_err.txt"
cat > "$dir/e.expected" <<'EOT'
struct T {
    std::optional<int64_t> a;
};

auto storage = make_storage("",
    make_table("t",
        make_column("a", &T::a)));
EOT
diff "$dir/e.expected" "$dir/e.txt"
cat > "$dir/e_err.expected" <<'EOT'
warning: REGEXP is not mapped to sqlite_orm codegen: sqlite_orm has no form for the application-defined regexp() function
warning: a construct in this statement is not mapped to sqlite_orm, so the statement is not generated
EOT
diff "$dir/e_err.expected" "$dir/e_err.txt"

status=0
"$cli" -e "SELECT a FROM t WHERE a GLOB;" > "$dir/glob.txt" 2> "$dir/glob_err.txt" || status=$?
test "$status" -eq 1
test ! -s "$dir/glob.txt"
cat > "$dir/glob_err.expected" <<'EOT'
parse error: unexpected token: ; at 1:29
EOT
diff "$dir/glob_err.expected" "$dir/glob_err.txt"

# SQLite stores a view over REGEXP without the regexp() function; only reading the view needs it.
"$sqlite3" "$dir/v.db" "CREATE TABLE t(a INTEGER); CREATE VIEW v AS SELECT a FROM t WHERE a REGEXP 'x';"

cat > "$dir/db_err.expected" <<'EOT'
warning: REGEXP is not mapped to sqlite_orm codegen: sqlite_orm has no form for the application-defined regexp() function
warning: CREATE VIEW v: sqlite_orm views use C++26 reflection (make_view + [[= "…"_orm_name]]); this code requires C++26 and will not compile under the selected C++ standard
warning: CREATE VIEW v: the SELECT holds a construct that is not mapped to sqlite_orm, so the view is not generated
EOT

"$cli" --db "$dir/v.db" > "$dir/db.txt" 2> "$dir/db_plain_err.txt"
cat > "$dir/db.expected" <<'EOT'
#pragma once

#include <sqlite_orm/sqlite_orm.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct T {
    std::optional<int64_t> a;
};


inline auto make_sqlite_schema_storage(const std::string& db_path) {
    using namespace sqlite_orm;
    return make_storage(db_path,
        make_table("t",
        make_column("a", &T::a)));
}
EOT
diff "$dir/db.expected" "$dir/db.txt"
cat "$dir/db_err.expected" > "$dir/db_plain_err.expected"
echo 'warning: CREATE VIEW `v` is not merged into make_storage()' >> "$dir/db_plain_err.expected"
diff "$dir/db_plain_err.expected" "$dir/db_plain_err.txt"

"$cli" --db "$dir/v.db" --json > "$dir/db.json" 2> "$dir/db_json_err.txt"
cat > "$dir/db_json.expected" <<'EOT'
{"coverage":{"generated":1,"total":2},"statements":[{"comments":[],"decisionPoints":[],"name":"t","ok":true,"tableName":"t","type":"table"},{"comments":[],"decisionPoints":[{"category":"column_ref_style","chosenCode":"&T::a","chosenValue":"member_pointer","id":1,"options":[{"code":"&T::a","comments":[],"description":"direct member pointer","hidden":false,"minCppStandard":14,"value":"member_pointer"},{"code":"column<T>(&T::a)","comments":[],"description":"explicit mapped type (inheritance / ambiguity)","hidden":false,"minCppStandard":14,"value":"column_pointer"}]}],"name":"v","ok":true,"tableName":"v","type":"view"}],"targetCppStandard":20}
EOT
diff "$dir/db_json.expected" "$dir/db.json"
diff "$dir/db_err.expected" "$dir/db_json_err.txt"
