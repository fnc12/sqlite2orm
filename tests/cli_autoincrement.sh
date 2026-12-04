#!/bin/sh
# AUTOINCREMENT is taken where sqlite3 takes it and refused where sqlite3 refuses it: a header with
# `primary_key().autoincrement()` on any other key compiles and fails on `sync_schema()`.
set -e

cli="$1"
sqlite3="$2"

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

check() {
    expected="$1"
    sql="$2"
    if "$sqlite3" :memory: "$sql" > /dev/null 2>&1; then engine=accept; else engine=refuse; fi
    if "$cli" -e "$sql" > /dev/null 2>&1; then ours=accept; else ours=refuse; fi
    if [ "$engine" != "$expected" ] || [ "$ours" != "$expected" ]; then
        echo "expected $expected, sqlite3: $engine, sqlite2orm: $ours: $sql"
        exit 1
    fi
}

check refuse 'CREATE TABLE t (v TEXT PRIMARY KEY AUTOINCREMENT)'
check refuse 'CREATE TABLE t (id INT PRIMARY KEY AUTOINCREMENT)'
check refuse 'CREATE TABLE t (id INTEGER PRIMARY KEY DESC AUTOINCREMENT)'
check refuse 'CREATE TABLE t (id INTEGER(5) PRIMARY KEY AUTOINCREMENT)'
check refuse 'CREATE TABLE t (id UNSIGNED INTEGER PRIMARY KEY AUTOINCREMENT)'
check refuse 'CREATE TABLE t (id PRIMARY KEY AUTOINCREMENT)'
check refuse 'CREATE TABLE t (v TEXT PRIMARY KEY AUTOINCREMENT) STRICT'
check refuse 'CREATE TABLE t (id INT PRIMARY KEY AUTOINCREMENT) STRICT'
check refuse 'CREATE TABLE t (id INTEGER PRIMARY KEY DESC AUTOINCREMENT) STRICT'
check refuse 'CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT) WITHOUT ROWID'
check refuse 'CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT) STRICT, WITHOUT ROWID'
check accept 'CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)'
check accept 'CREATE TABLE t (id integer PRIMARY KEY AUTOINCREMENT)'
check accept 'CREATE TABLE t (id "INTEGER" PRIMARY KEY AUTOINCREMENT)'
check accept 'CREATE TABLE t (id INTEGER PRIMARY KEY ASC AUTOINCREMENT)'
check accept 'CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT) STRICT'
check refuse 'CREATE TABLE t (id INT, PRIMARY KEY (id AUTOINCREMENT))'
check refuse 'CREATE TABLE t (id, PRIMARY KEY (id AUTOINCREMENT))'
check refuse 'CREATE TABLE t (id INTEGER, x TEXT, PRIMARY KEY (x AUTOINCREMENT))'
check refuse 'CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a, b AUTOINCREMENT))'
check refuse 'CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a AUTOINCREMENT, b))'
check refuse 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id) AUTOINCREMENT)'
check refuse 'CREATE TABLE t (id INTEGER, UNIQUE (id AUTOINCREMENT))'
check refuse 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT)) WITHOUT ROWID'
check accept 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT))'
check accept 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id DESC AUTOINCREMENT))'
check accept 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id COLLATE NOCASE AUTOINCREMENT))'
check accept 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT) ON CONFLICT REPLACE)'
check accept 'CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT)) STRICT'

# The refusal names the rule sqlite3 refuses by.
status=0
"$cli" -e 'CREATE TABLE t (id INTEGER PRIMARY KEY DESC AUTOINCREMENT)' > "$dir/out.txt" 2> "$dir/err.txt" || status=$?
test "$status" -eq 1
cat > "$dir/err.expected" <<'EOT'
validation: AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY: id (CreateTableNode)
EOT
diff "$dir/err.expected" "$dir/err.txt"
