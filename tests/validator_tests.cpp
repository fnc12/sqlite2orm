#include <sqlite2orm/tokenizer.h>
#include <sqlite2orm/parser.h>
#include <sqlite2orm/validator.h>
#include <catch2/catch_all.hpp>

using namespace sqlite2orm;

namespace {
    std::vector<ValidationError> validate(std::string_view sql) {
        Tokenizer tokenizer;
        auto tokens = tokenizer.tokenize(sql);
        Parser parser;
        auto parseResult = parser.parse(std::move(tokens));
        REQUIRE(parseResult);
        Validator validator;
        return validator.validate(*parseResult.astNodePointer);
    }
}

// SQLite takes a unary plus over any expression and answers the operand's own value, so nothing
// about one keeps a statement out of sqlite_orm: codegen emits the operand and nothing else.
// sqlite3 3.51 over `users(a INTEGER)` holding 7 answers `+a`, `+a + 1` and `+upper(a)` with
// 7, 8 and 7.
TEST_CASE("validator: unary plus is valid") {
    REQUIRE(validate("+5").empty());
    REQUIRE(validate("+a").empty());
    REQUIRE(validate("SELECT +a;").empty());
    REQUIRE(validate("SELECT +a + 1;").empty());
    REQUIRE(validate("SELECT 1 + +a;").empty());
    REQUIRE(validate("SELECT +upper(a);").empty());
}

// SQLite reads the sign of a minus down to the literal through a unary plus and through
// parentheses, so the one literal whose negation it refuses is refused behind either: sqlite3 3.51
// answers `SELECT -0x8000000000000000`, `-+0x8000000000000000`, `-(+0x8000000000000000)` and
// `- + + 0x8000000000000000` with the same `hex literal too big: -0x8000000000000000`. Only the
// innermost sign is read as part of the literal, so `-+-0x8000000000000000` — which SQLite refuses
// too — is reported once, by the minus that stands on the literal.
TEST_CASE("validator: a sign over a unary plus still reaches the literal it stands on") {
    const std::vector<ValidationError> hexTooBig{
        {"hex literal too big: -0x8000000000000000", {1, 1}, "UnaryOperatorNode"}};
    REQUIRE(validate("-0x8000000000000000") == hexTooBig);
    REQUIRE(validate("-+0x8000000000000000") == hexTooBig);
    REQUIRE(validate("- + + 0x8000000000000000") == hexTooBig);
    REQUIRE(validate("-+-0x8000000000000000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 3}, "UnaryOperatorNode"}});
    // A COLLATE is not read through: sqlite3 answers `-+(0x8000000000000000 COLLATE BINARY)` with
    // the negation 9.22337203685478e+18 rather than refusing it, so neither does the validator.
    REQUIRE(validate("-+(0x8000000000000000 COLLATE BINARY)").empty());
    REQUIRE(validate("+0x8000000000000000").empty());
}

TEST_CASE("validator: unary minus is valid") {
    REQUIRE(validate("-5").empty());
}

// `0x8000000000000000` is INT64_MIN, so SQLite takes the literal on its own and refuses its
// negation: `SELECT -0x8000000000000000` is `hex literal too big` in sqlite3 3.51, through
// parentheses and a second sign too, while every neighbouring value is accepted.
TEST_CASE("validator: negating the hex literal for INT64_MIN is rejected") {
    REQUIRE(validate("-0x8000000000000000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 1}, "UnaryOperatorNode"}});
    REQUIRE(validate("-(0x8000000000000000)") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 1}, "UnaryOperatorNode"}});
    REQUIRE(validate("- -0x8000000000000000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 3}, "UnaryOperatorNode"}});
    // SQLite spells the literal back with the separators taken out and the leading zeros left in.
    REQUIRE(validate("-0x8000_0000_0000_0000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 1}, "UnaryOperatorNode"}});
    REQUIRE(validate("-0x0_8000_0000_0000_0000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x08000000000000000", {1, 1}, "UnaryOperatorNode"}});
    REQUIRE(validate("0x8000000000000000").empty());
    REQUIRE(validate("-0x8000000000000001").empty());
    REQUIRE(validate("-0x7FFFFFFFFFFFFFFF").empty());
    REQUIRE(validate("-0xFFFFFFFFFFFFFFFF").empty());
    REQUIRE(validate("-9223372036854775808").empty());
}

TEST_CASE("validator: bitwise not is valid") {
    REQUIRE(validate("~5").empty());
}

TEST_CASE("validator: nested unary plus in expression") {
    REQUIRE(validate("a + +b").empty());
    REQUIRE(validate("+ +a").empty());
}

TEST_CASE("validator: no errors for binary operators") {
    REQUIRE(validate("a + b * c").empty());
}

TEST_CASE("validator: literals and columns have no errors") {
    REQUIRE(validate("42").empty());
    REQUIRE(validate("a").empty());
    REQUIRE(validate("'hello'").empty());
}

TEST_CASE("validator: known functions are valid") {
    REQUIRE(validate("abs(a)").empty());
    REQUIRE(validate("count(*)").empty());
    REQUIRE(validate("coalesce(a, b, 0)").empty());
    REQUIRE(validate("lower(name)").empty());
    REQUIRE(validate("round(x, 2)").empty());
    REQUIRE(validate("date('now')").empty());
    REQUIRE(validate("json_extract(data, '$.key')").empty());
}

TEST_CASE("validator: unknown function is accepted as user-defined") {
    // Unknown functions are treated as user-defined/extension functions (codegen emits a
    // func<>() call plus a stub), so validation no longer rejects them.
    REQUIRE(validate("my_custom_func(a)").empty());
}

TEST_CASE("validator: known function case insensitive") {
    REQUIRE(validate("ABS(a)").empty());
    REQUIRE(validate("Count(*)").empty());
}

TEST_CASE("validator: CAST is valid") {
    REQUIRE(validate("CAST(a AS INTEGER)").empty());
}

TEST_CASE("validator: CAST validates operand") {
    REQUIRE(validate("CAST(-0x8000000000000000 AS INTEGER)") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 6}, "UnaryOperatorNode"}});
}

TEST_CASE("validator: NATURAL LEFT JOIN not supported") {
    REQUIRE(validate("SELECT * FROM users NATURAL LEFT JOIN posts") ==
            std::vector<ValidationError>{{"NATURAL LEFT JOIN is not supported in sqlite_orm", {1, 1}, "SelectNode"}});
}

TEST_CASE("validator: INNER JOIN without ON fails") {
    REQUIRE(validate("SELECT * FROM users INNER JOIN posts") ==
            std::vector<ValidationError>{{"JOIN requires ON or USING clause", {1, 1}, "SelectNode"}});
}

TEST_CASE("validator: subselect in FROM not supported") {
    REQUIRE(validate("SELECT n FROM (SELECT 1 AS n) AS t") ==
            std::vector<ValidationError>{{"subselect in FROM is not supported in sqlite_orm", {1, 16}, "SelectNode"}});
}

TEST_CASE("validator: CASE is valid") {
    REQUIRE(validate("CASE WHEN a > 0 THEN 1 ELSE 0 END").empty());
}

TEST_CASE("validator: CASE validates branches") {
    REQUIRE(validate("CASE WHEN -0x8000000000000000 THEN 1 END") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 11}, "UnaryOperatorNode"}});
}

TEST_CASE("validator: validates function arguments recursively") {
    REQUIRE(validate("abs(-0x8000000000000000)") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 5}, "UnaryOperatorNode"}});
}

// LIMIT and OFFSET hold whole expressions, so the same rules apply there as in any other clause.
TEST_CASE("validator: validates the LIMIT expression") {
    REQUIRE(validate("SELECT a FROM users LIMIT -0x8000000000000000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 27}, "UnaryOperatorNode"}});
    REQUIRE(validate("SELECT a FROM users LIMIT 5, -0x8000000000000000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 30}, "UnaryOperatorNode"}});
}

TEST_CASE("validator: validates the OFFSET expression") {
    REQUIRE(validate("SELECT a FROM users LIMIT 1 OFFSET -0x8000000000000000") ==
            std::vector<ValidationError>{{"hex literal too big: -0x8000000000000000", {1, 36}, "UnaryOperatorNode"}});
}

TEST_CASE("validator: an expression LIMIT is valid") {
    REQUIRE(validate("SELECT a FROM users LIMIT -1").empty());
    REQUIRE(validate("SELECT a FROM users LIMIT +1").empty());
    REQUIRE(validate("SELECT a FROM users LIMIT 5, +1").empty());
    REQUIRE(validate("SELECT a FROM users LIMIT 1 OFFSET +2").empty());
    REQUIRE(validate("SELECT a FROM users LIMIT 2 * 3 OFFSET -1").empty());
}

// --- Phase 9: CREATE TABLE ---

TEST_CASE("validator: CREATE TABLE is valid") {
    REQUIRE(validate("CREATE TABLE users (id INTEGER, name TEXT)").empty());
}

TEST_CASE("validator: CREATE TABLE - duplicate column") {
    auto errors = validate("CREATE TABLE t (a INTEGER, a TEXT)");
    REQUIRE(errors == std::vector<ValidationError>{{"duplicate column name: a", {}, "CreateTableNode"}});
}

TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT without PRIMARY KEY") {
    auto errors = validate("CREATE TABLE t (id INTEGER AUTOINCREMENT)");
    REQUIRE(errors ==
            std::vector<ValidationError>{{"AUTOINCREMENT requires PRIMARY KEY on column: id", {}, "CreateTableNode"}});
}

TEST_CASE("validator: CREATE TABLE - PRIMARY KEY AUTOINCREMENT is valid") {
    REQUIRE(validate("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)").empty());
}

// SQLite takes AUTOINCREMENT only on the key it makes the rowid alias of, and refuses the statement
// otherwise; sqlite_orm takes `primary_key().autoincrement()` on any of them and fails on
// `sync_schema()`. Accept and refuse below are sqlite3 3.51.0's.
TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT on a key that is not INTEGER") {
    using Errors = std::vector<ValidationError>;
    const Errors onV{{"AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY: v", {}, "CreateTableNode"}};
    const Errors onId{{"AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY: id", {}, "CreateTableNode"}};
    REQUIRE(validate("CREATE TABLE t (v TEXT PRIMARY KEY AUTOINCREMENT)") == onV);
    REQUIRE(validate("CREATE TABLE t (id INT PRIMARY KEY AUTOINCREMENT)") == onId);
    REQUIRE(validate("CREATE TABLE t (id INTEGER(5) PRIMARY KEY AUTOINCREMENT)") == onId);
    REQUIRE(validate("CREATE TABLE t (id UNSIGNED INTEGER PRIMARY KEY AUTOINCREMENT)") == onId);
    REQUIRE(validate("CREATE TABLE t (id PRIMARY KEY AUTOINCREMENT)") == onId);
    REQUIRE(validate("CREATE TABLE t (v TEXT PRIMARY KEY AUTOINCREMENT) STRICT") == onV);
    REQUIRE(validate("CREATE TABLE t (id INT PRIMARY KEY AUTOINCREMENT) STRICT") == onId);
}

TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT on a DESC key") {
    const std::vector<ValidationError> expected{
        {"AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY: id", {}, "CreateTableNode"}};
    REQUIRE(validate("CREATE TABLE t (id INTEGER PRIMARY KEY DESC AUTOINCREMENT)") == expected);
    REQUIRE(validate("CREATE TABLE t (id INTEGER PRIMARY KEY DESC AUTOINCREMENT) STRICT") == expected);
}

TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT on a WITHOUT ROWID table") {
    REQUIRE(
        validate("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT) WITHOUT ROWID") ==
        std::vector<ValidationError>{{"AUTOINCREMENT not allowed on WITHOUT ROWID tables: id", {}, "CreateTableNode"}});
    REQUIRE(
        validate("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT) STRICT, WITHOUT ROWID") ==
        std::vector<ValidationError>{{"AUTOINCREMENT not allowed on WITHOUT ROWID tables: id", {}, "CreateTableNode"}});
    // The type is checked first, so a table refused for both is refused for the type.
    REQUIRE(validate("CREATE TABLE t (id INT PRIMARY KEY AUTOINCREMENT) WITHOUT ROWID") ==
            std::vector<ValidationError>{
                {"AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY: id", {}, "CreateTableNode"}});
}

TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT on an INTEGER PRIMARY KEY in any spelling is valid") {
    REQUIRE(validate("CREATE TABLE t (id integer PRIMARY KEY AUTOINCREMENT)").empty());
    REQUIRE(validate("CREATE TABLE t (id \"INTEGER\" PRIMARY KEY AUTOINCREMENT)").empty());
    REQUIRE(validate("CREATE TABLE t (id [INTEGER] PRIMARY KEY AUTOINCREMENT)").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER PRIMARY KEY ASC AUTOINCREMENT)").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER PRIMARY KEY ON CONFLICT REPLACE AUTOINCREMENT)").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT) STRICT").empty());
}

// The same rule for the AUTOINCREMENT of a table-level key, `PRIMARY KEY(id AUTOINCREMENT)`, with one
// difference: a DESC or a collation there leaves the key the rowid alias, and sqlite3 takes it.
// Checked against sqlite3 3.51.0.
TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT of a table-level key over an INTEGER column is valid") {
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT))").empty());
    REQUIRE(validate("CREATE TABLE t (id integer, PRIMARY KEY (\"ID\" AUTOINCREMENT))").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id DESC AUTOINCREMENT))").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id COLLATE NOCASE AUTOINCREMENT))").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT) ON CONFLICT REPLACE)").empty());
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT)) STRICT").empty());
}

TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT of a table-level key that is not one INTEGER column") {
    using Errors = std::vector<ValidationError>;
    const auto refused = [](std::string columns) {
        return Errors{{"AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY: " + columns, {}, "CreateTableNode"}};
    };
    REQUIRE(validate("CREATE TABLE t (id INT, PRIMARY KEY (id AUTOINCREMENT))") == refused("id"));
    REQUIRE(validate("CREATE TABLE t (id, PRIMARY KEY (id AUTOINCREMENT))") == refused("id"));
    REQUIRE(validate("CREATE TABLE t (id INTEGER, x TEXT, PRIMARY KEY (x AUTOINCREMENT))") == refused("x"));
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (nope AUTOINCREMENT))") == refused("nope"));
    REQUIRE(validate("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a, b AUTOINCREMENT))") == refused("a, b"));
    REQUIRE(validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id, id AUTOINCREMENT))") == refused("id, id"));
    REQUIRE(validate("CREATE TABLE t (id INT, PRIMARY KEY (id AUTOINCREMENT)) WITHOUT ROWID") == refused("id"));
}

TEST_CASE("validator: CREATE TABLE - AUTOINCREMENT of a table-level key on a WITHOUT ROWID table") {
    REQUIRE(
        validate("CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT)) WITHOUT ROWID") ==
        std::vector<ValidationError>{{"AUTOINCREMENT not allowed on WITHOUT ROWID tables: id", {}, "CreateTableNode"}});
}

TEST_CASE("validator: CREATE TABLE - NOT NULL is valid") {
    REQUIRE(validate("CREATE TABLE t (name TEXT NOT NULL)").empty());
}

TEST_CASE("validator: INSERT VALUES without column list is valid") {
    REQUIRE(validate("INSERT INTO users VALUES (1, 'a')").empty());
}

TEST_CASE("validator: CREATE TRIGGER with body") {
    REQUIRE(validate("CREATE TRIGGER tr AFTER INSERT ON users BEGIN DELETE FROM users; END").empty());
}

TEST_CASE("validator: CREATE TRIGGER empty body") {
    CreateTriggerNode node(SourceLocation{});
    node.triggerName = "x";
    node.tableName = "t";
    const std::vector<ValidationError> expectedErrors{
        {"CREATE TRIGGER body must contain at least one statement", {}, "CreateTriggerNode"}};
    Validator validator;
    REQUIRE(validator.validate(node) == expectedErrors);
}

TEST_CASE("validator: RAISE FAIL without message") {
    RaiseNode node(RaiseKind::fail, nullptr, SourceLocation{});
    const std::vector<ValidationError> expectedErrors{
        {"RAISE(ROLLBACK|ABORT|FAIL) requires a message expression", {}, "RaiseNode"}};
    Validator validator;
    REQUIRE(validator.validate(node) == expectedErrors);
}

TEST_CASE("validator: CREATE INDEX with columns") {
    REQUIRE(validate("CREATE INDEX i ON users (id)").empty());
}

TEST_CASE("validator: CREATE INDEX empty column list") {
    CreateIndexNode node(SourceLocation{});
    node.indexName = "bad";
    node.tableName = "t";
    const std::vector<ValidationError> expectedErrors{
        {"CREATE INDEX requires at least one indexed column", {}, "CreateIndexNode"}};
    Validator validator;
    REQUIRE(validator.validate(node) == expectedErrors);
}

TEST_CASE("validator: FTS5 virtual table requires column arguments") {
    const std::vector<ValidationError> expectedErrors{
        {"FTS5 virtual table requires at least one module argument (column)", {}, "CreateVirtualTableNode"}};
    REQUIRE(validate("CREATE VIRTUAL TABLE v USING fts5()") == expectedErrors);
}

TEST_CASE("validator: dbstat at most one argument") {
    const std::vector<ValidationError> expectedErrors{
        {"dbstat virtual table accepts at most one optional schema argument", {}, "CreateVirtualTableNode"}};
    REQUIRE(validate("CREATE VIRTUAL TABLE d USING dbstat('a', 'b')") == expectedErrors);
}

TEST_CASE("validator: RTREE wrong column count") {
    const std::vector<ValidationError> expectedErrors{
        {"RTREE virtual table must declare 3, 5, 7, 9, or 11 column arguments", {}, "CreateVirtualTableNode"}};
    REQUIRE(validate("CREATE VIRTUAL TABLE r USING rtree(a, b)") == expectedErrors);
}

TEST_CASE("validator: RTREE requires arguments") {
    const std::vector<ValidationError> expectedErrors{
        {"RTREE virtual table requires module column arguments", {}, "CreateVirtualTableNode"}};
    REQUIRE(validate("CREATE VIRTUAL TABLE r USING rtree") == expectedErrors);
}

TEST_CASE("validator: valid virtual table statements") {
    REQUIRE(validate("CREATE VIRTUAL TABLE x USING fts5(t)").empty());
    REQUIRE(validate("CREATE VIRTUAL TABLE y USING rtree(i, a, b)").empty());
    REQUIRE(validate("CREATE VIRTUAL TABLE z USING dbstat").empty());
}

TEST_CASE("validator: CREATE VIEW maps to make_view()") {
    REQUIRE(validate("CREATE VIEW v AS SELECT 1;").empty());
    REQUIRE(validate("CREATE VIEW main.v AS SELECT 1;").empty());
}

TEST_CASE("validator: CREATE VIEW inner SELECT is still validated") {
    REQUIRE_FALSE(validate("CREATE VIEW v AS SELECT -0x8000000000000000;").empty());
}

TEST_CASE("validator: ALTER TABLE points to sync_schema") {
    REQUIRE(validate("ALTER TABLE users ADD COLUMN x INTEGER;") ==
            std::vector<ValidationError>{
                {"ALTER TABLE users is not mapped to standalone calls; in sqlite_orm schema alignment is done via "
                 "storage.sync_schema() from your make_storage(...) definition",
                 {1, 1},
                 "AlterTableStatementNode"}});
}

TEST_CASE("validator: table-function in FROM gives validation error") {
    REQUIRE(validate("SELECT * FROM generate_series(1, 10)") ==
            std::vector<ValidationError>{
                {"table-valued function in FROM is not supported in sqlite_orm codegen", {1, 1}, "SelectNode"}});
}

TEST_CASE("validator: bind parameter is allowed") {
    REQUIRE(validate("SELECT ? FROM t").empty());
}

TEST_CASE("validator: IN table-name gives validation error") {
    REQUIRE(validate("SELECT * FROM t WHERE x IN tbl") ==
            std::vector<ValidationError>{{"IN table-name is not supported in sqlite_orm", {1, 25}, "InNode"}});
}

TEST_CASE("validator: IN single-quoted table-name gives validation error") {
    REQUIRE(validate("SELECT * FROM t WHERE x IN 'tbl'") ==
            std::vector<ValidationError>{{"IN table-name is not supported in sqlite_orm", {1, 25}, "InNode"}});
}

TEST_CASE("validator: IN CTE table-name is valid") {
    REQUIRE(validate("WITH c AS (SELECT 1 AS a) SELECT * FROM t WHERE x IN c").empty());
}

TEST_CASE("validator: IN single-quoted CTE table-name is valid") {
    REQUIRE(validate("WITH c AS (SELECT 1 AS a) SELECT * FROM t WHERE x IN 'c'").empty());
}

// sqlite_orm spells the whole IS family — `is()`, `is_not()`, `is_distinct_from()` and
// `is_not_distinct_from()` — so none of it is refused before codegen.
TEST_CASE("validator: IS and IS NOT over any expression are valid") {
    REQUIRE(validate("SELECT a IS b FROM t").empty());
    REQUIRE(validate("SELECT a IS NOT b FROM t").empty());
}

// `a IS NULL - 1` is `a IS (NULL - 1)` in SQLite, i.e. a binary IS over an expression and not the
// is_null predicate. sqlite3 3.51 answers `SELECT 7 IS NULL - 1` with 0 and
// `SELECT 7 IS NOT NULL - 1` with 1.
TEST_CASE("validator: IS NULL over an expression is valid") {
    REQUIRE(validate("SELECT a IS NULL - 1 FROM t").empty());
    REQUIRE(validate("SELECT a IS NOT NULL - 1 FROM t").empty());
}

TEST_CASE("validator: IS [NOT] DISTINCT FROM is valid") {
    REQUIRE(validate("SELECT a IS DISTINCT FROM b FROM t").empty());
    REQUIRE(validate("SELECT a IS NOT DISTINCT FROM b FROM t").empty());
}

TEST_CASE("validator: STRICT table passes validation (codegen warns instead)") {
    REQUIRE(validate("CREATE TABLE t (a TEXT) STRICT") == std::vector<ValidationError>{});
}

TEST_CASE("validator: UPDATE FROM gives validation error") {
    REQUIRE(validate("UPDATE t SET a = 1 FROM b WHERE t.id = b.id") ==
            std::vector<ValidationError>{{"UPDATE ... FROM ... is not supported in sqlite_orm", {1, 1}, "UpdateNode"}});
}

TEST_CASE("validator: SAVEPOINT is supported") {
    REQUIRE(validate("SAVEPOINT sp1") == std::vector<ValidationError>{});
}

TEST_CASE("validator: RELEASE is supported") {
    REQUIRE(validate("RELEASE sp1") == std::vector<ValidationError>{});
}

TEST_CASE("validator: ROLLBACK TO SAVEPOINT is supported") {
    REQUIRE(validate("ROLLBACK TO SAVEPOINT sp1") == std::vector<ValidationError>{});
}

TEST_CASE("validator: ATTACH DATABASE gives validation error") {
    REQUIRE(
        validate("ATTACH 'test.db' AS aux") ==
        std::vector<ValidationError>{{"ATTACH DATABASE is not supported in sqlite_orm", {1, 1}, "AttachDatabaseNode"}});
}

TEST_CASE("validator: DETACH DATABASE gives validation error") {
    REQUIRE(
        validate("DETACH aux") ==
        std::vector<ValidationError>{{"DETACH DATABASE is not supported in sqlite_orm", {1, 1}, "DetachDatabaseNode"}});
}

TEST_CASE("validator: ANALYZE gives validation error") {
    REQUIRE(validate("ANALYZE") ==
            std::vector<ValidationError>{{"ANALYZE is not supported in sqlite_orm", {1, 1}, "AnalyzeNode"}});
}

TEST_CASE("validator: REINDEX gives validation error") {
    REQUIRE(validate("REINDEX") ==
            std::vector<ValidationError>{{"REINDEX is not supported in sqlite_orm", {1, 1}, "ReindexNode"}});
}

TEST_CASE("validator: PRAGMA journal_mode is allowed") {
    REQUIRE(validate("PRAGMA journal_mode") == std::vector<ValidationError>{});
}

TEST_CASE("validator: unknown PRAGMA gives validation error") {
    REQUIRE(validate("PRAGMA foreign_keys") ==
            std::vector<ValidationError>{{"PRAGMA foreign_keys is not wrapped by sqlite_orm::storage::pragma "
                                          "(see sqlite_orm dev/pragma.h for supported pragmas)",
                                          {1, 1},
                                          "PragmaNode"}});
}

TEST_CASE("validator: schema-qualified PRAGMA gives validation error") {
    REQUIRE(validate("PRAGMA main.journal_mode") ==
            std::vector<ValidationError>{{"schema-qualified PRAGMA is not represented in sqlite_orm::storage::pragma "
                                          "(use the main database connection only)",
                                          {1, 1},
                                          "PragmaNode"}});
}

TEST_CASE("validator: EXPLAIN gives validation error") {
    REQUIRE(validate("EXPLAIN SELECT 1") ==
            std::vector<ValidationError>{{"EXPLAIN is not supported in sqlite_orm", {1, 1}, "ExplainNode"}});
}

TEST_CASE("validator: NULLS FIRST gives validation error") {
    REQUIRE(validate("SELECT * FROM t ORDER BY a NULLS FIRST") ==
            std::vector<ValidationError>{
                {"NULLS FIRST / NULLS LAST is not supported in sqlite_orm", {1, 1}, "SelectNode"}});
}

TEST_CASE("validator: INSERT RETURNING gives validation error") {
    REQUIRE(validate("INSERT INTO t (a) VALUES (1) RETURNING id") ==
            std::vector<ValidationError>{{"RETURNING clause is not supported in sqlite_orm", {1, 1}, "InsertNode"}});
}

TEST_CASE("validator: DELETE RETURNING gives validation error") {
    REQUIRE(validate("DELETE FROM t WHERE id = 1 RETURNING id") ==
            std::vector<ValidationError>{{"RETURNING clause is not supported in sqlite_orm", {1, 1}, "DeleteNode"}});
}
