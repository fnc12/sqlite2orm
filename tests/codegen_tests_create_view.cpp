#include "codegen_tests_common.hpp"

namespace {

    /**
     *  The warning every view carries below C++26 (views need reflection). `displayName` is the
     *  name as it appears in the DDL; the span underlines the statement's opening keywords as the
     *  source writes them, `CREATE VIEW` (11 chars) unless `headerLength` says otherwise.
     */
    CodegenWarning cpp26ViewWarning(const std::string& displayName, size_t line, size_t headerLength = 11) {
        return {"CREATE VIEW " + displayName +
                    ": sqlite_orm views use C++26 reflection (make_view + [[= \"…\"_orm_name]]); this code "
                    "requires C++26 and will not compile under the selected C++ standard",
                SourceLocation{line, 1},
                headerLength};
    }

}  // namespace

TEST_CASE("codegen: CREATE VIEW - standalone, types fall back to name heuristics") {
    auto result = generateFull("CREATE VIEW v AS SELECT id, name FROM users;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int id = 0;\n"
                           "    std::string name;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(&Users::id, &Users::name))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: type of column `id` could not be inferred; defaulting to int", SourceLocation{1, 25}, 2},
                {"view v: type of column `name` could not be inferred; defaulting to std::string",
                 SourceLocation{1, 29},
                 4},
                cpp26ViewWarning("v", 1)});
}

// A CAST to BOOLEAN converts by the NUMERIC affinity BOOLEAN falls through to, so the view column
// holds the 7 sqlite3 3.51 answers `CAST(7 AS BOOLEAN)` with, and a `bool` field would read it back
// as 1. The field takes the type the `cast<int64_t>` in the body is read through.
TEST_CASE("codegen: CREATE VIEW - a CAST to BOOLEAN is not read into a bool field") {
    auto result = generateFull("CREATE VIEW v AS SELECT CAST(7 AS BOOLEAN) AS b;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int64_t b = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(cast<int64_t>(7))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CAST to BOOLEAN converts by NUMERIC affinity, which keeps a whole number an INTEGER and a "
                 "fractional one a REAL, and sqlite_orm has no cast that writes NUMERIC: it is generated as "
                 "`cast<int64_t>`, which writes CAST(… AS INTEGER) and truncates a fractional value (CAST(1.5 AS "
                 "BOOLEAN) is 1.5 in SQLite and 1 here)",
                 SourceLocation{1, 25},
                 18},
                cpp26ViewWarning("v", 1)});
}

// A view is created from the text sqlite_orm serializes its body into, the way a table and a
// trigger are, so an infinity written in the body does not survive `sync_schema()` either. SQLite
// stores a view body without compiling it, so it is the query against the view that is refused and
// not the CREATE VIEW.
TEST_CASE("codegen: CREATE VIEW - an infinity in the body warns that querying the view fails") {
    auto result = generateLastOfBatch("CREATE TABLE t (x REAL);\nCREATE VIEW v AS SELECT x + 9e999 AS z FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<double> z;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(c(&T::x) + std::numeric_limits<double>::infinity())));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v uses 9e999, an infinity: sqlite_orm writes an infinity into DDL as `inf`, which SQLite "
                 "reads as a column name rather than as a number, so sync_schema() creates a view that refuses "
                 "every query against it (\"no such column: inf\")",
                 SourceLocation{2, 29},
                 5},
                cpp26ViewWarning("v", 2)});
}

// And a view that is not generated is the same case as a table that is not: there is no CREATE
// VIEW for `sync_schema()` to run, so the infinity in its body stops nothing and is not named. The
// body still generates — the columns of `unknowntbl` are what cannot be derived — and SQLite keeps
// this declaration in sqlite_master all the same (checked on sqlite3 3.51.0), a view over a table
// that is not there being an error only when the view is queried.
TEST_CASE("codegen: CREATE VIEW - an infinity in a view that is not generated is not warned about") {
    auto result = generateFull("CREATE VIEW v AS SELECT * FROM unknowntbl WHERE x < 9e999;");
    REQUIRE(result.code == "/* CREATE VIEW v \xe2\x80\x94 not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CREATE VIEW v: columns of table `unknowntbl` are unknown; cannot derive view columns from "
                 "SELECT *"}});
    REQUIRE(result.errors.empty());
}

// The body of a view goes through the same select-subexpression generator a subquery does, so a
// HAVING with no GROUP BY in it leaves the view ungenerated instead of the view being declared over
// the query without the condition. SQLite stores such a view and answers rows from it (checked on
// sqlite3 3.51.0).
TEST_CASE("codegen: CREATE VIEW - HAVING and no GROUP BY in the body leaves the view ungenerated") {
    auto result = generateLastOfBatch("CREATE TABLE users (id INTEGER, name TEXT);\n"
                                      "CREATE VIEW v AS SELECT count(*) FROM users HAVING count(*) > 1;");
    REQUIRE(result.code == "/* CREATE VIEW v \xe2\x80\x94 not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"HAVING without GROUP BY in subquery is not mapped to sqlite_orm select(...)"},
                                        {"CREATE VIEW v: SELECT is not supported for sqlite_orm code generation"}});
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: CREATE VIEW - reflection comment attached") {
    auto result = generateFull("CREATE VIEW v AS SELECT id FROM users;");
    // Anchored at the statement's opening keywords, as the warning about the same mapping is.
    REQUIRE(result.comments ==
            std::vector<CodegenComment>{
                CodegenComment{"SQL views map to sqlite_orm's reflection-based `make_view<T>()`: the struct's fields "
                               "and the `[[= \"…\"_orm_name]]` annotation require a C++26 compiler with reflection "
                               "(P2996/P3394). sqlite_orm detects support automatically "
                               "(SQLITE_ORM_REFLECTION_SUPPORTED enables SQLITE_ORM_WITH_VIEW); on older compilers "
                               "this code does not compile.",
                               SourceLocation{1, 1},
                               11}});
}

// The view body is generated through the subquery form of the SELECT generator, which is where the
// comments its expressions record used to stop: a consumer reading `statements[].comments` of
// `--db --json` saw the reflection note and nothing about the CAST in the generated code.
TEST_CASE("codegen: CREATE VIEW - a comment from the view body is attached too") {
    auto result = generateLastOfBatch("CREATE TABLE t (a INTEGER, b TEXT);\n"
                                      "CREATE VIEW v AS SELECT 1 - (b LIKE 'x') FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<int64_t> column_1;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(c(1) - cast<int64_t>(like(&T::b, \"x\")))));");
    // The body's hint underlines the predicate the CAST went around, on the line the view is
    // written on; the view's own underlines the keywords that open the statement.
    REQUIRE(result.comments ==
            std::vector<CodegenComment>{
                CodegenComment{"A predicate under an operator is generated as `cast<int64_t>(predicate)`: sqlite_orm "
                               "serializes IN, BETWEEN, LIKE, GLOB, MATCH, IS [NOT] NULL and NOT without "
                               "parentheses, and SQLite binds them looser than the operator around them, so "
                               "`1 - (a IS NULL)` would be read back as `(1 - a) IS NULL`. The CAST delimits the "
                               "predicate and leaves what it stands for alone — a predicate is 0, 1 or NULL, and a "
                               "CAST to INTEGER keeps all three, typeof included.",
                               SourceLocation{2, 29},
                               12},
                CodegenComment{"SQL views map to sqlite_orm's reflection-based `make_view<T>()`: the struct's fields "
                               "and the `[[= \"…\"_orm_name]]` annotation require a C++26 compiler with reflection "
                               "(P2996/P3394). sqlite_orm detects support automatically "
                               "(SQLITE_ORM_REFLECTION_SUPPORTED enables SQLITE_ORM_WITH_VIEW); on older compilers "
                               "this code does not compile.",
                               SourceLocation{2, 1},
                               11}});
}

TEST_CASE("codegen: CREATE VIEW - field types from CREATE TABLE in same batch") {
    auto result = generateLastOfBatch("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, age INTEGER NOT NULL);\n"
                                      "CREATE VIEW adults AS SELECT id, name FROM users WHERE age >= 18;");
    REQUIRE(result.code ==
            "struct [[= \"adults\"_orm_name]] Adults {\n"
            "    std::optional<int64_t> id;\n"
            "    std::optional<std::string> name;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<Adults>(select(columns(&Users::id, &Users::name), where(c(&Users::age) >= 18))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("adults", 2)});
}

TEST_CASE("codegen: CREATE VIEW - explicit column list names the fields") {
    auto result = generateLastOfBatch("CREATE TABLE t (x INTEGER NOT NULL);\n"
                                      "CREATE VIEW v2(doubled) AS SELECT x * 2 FROM t;");
    REQUIRE(result.code == "struct [[= \"v2\"_orm_name]] V2 {\n"
                           "    int64_t doubled = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V2>(select(c(&T::x) * 2)));");
}

TEST_CASE("codegen: CREATE VIEW - SELECT * expands source table columns") {
    auto result = generateLastOfBatch("CREATE TABLE point (x REAL NOT NULL, y REAL NOT NULL);\n"
                                      "CREATE VIEW pts AS SELECT * FROM point;");
    REQUIRE(result.code == "struct [[= \"pts\"_orm_name]] Pts {\n"
                           "    double x = 0.0;\n"
                           "    double y = 0.0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<Pts>(select(asterisk<Point>())));");
}

TEST_CASE("codegen: CREATE VIEW - qualified star with alias expands source table columns") {
    auto result = generateLastOfBatch("CREATE TABLE point (x REAL NOT NULL, y REAL NOT NULL);\n"
                                      "CREATE VIEW pts2 AS SELECT p.* FROM point p;");
    REQUIRE(result.code == "struct [[= \"pts2\"_orm_name]] Pts2 {\n"
                           "    double x = 0.0;\n"
                           "    double y = 0.0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<Pts2>(select(asterisk<alias_a<Point>>())));");
}

// `avg` over no row is NULL while `count(*)` is 0 (card 451).
TEST_CASE("codegen: CREATE VIEW - aggregate functions infer int/double") {
    auto result =
        generateLastOfBatch("CREATE TABLE emp (salary REAL NOT NULL);\n"
                            "CREATE VIEW stats AS SELECT count(*) AS cnt, avg(salary) AS avg_salary FROM emp;");
    REQUIRE(result.code == "struct [[= \"stats\"_orm_name]] Stats {\n"
                           "    int cnt = 0;\n"
                           "    std::optional<double> avg_salary;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<Stats>(select(columns(count<Emp>(), avg(&Emp::salary)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("stats", 2)});
}

TEST_CASE("codegen: CREATE VIEW - schema-qualified name warns and uses bare name") {
    auto result = generateFull("CREATE VIEW main.v AS SELECT 1;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int64_t column_1 = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(1)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                "schema-qualified view name is not represented in sqlite_orm; generated code uses unqualified "
                "view name only",
                "view v: SELECT column 1 has no name; using synthesized field name `column_1`",
                cpp26ViewWarning("main.v", 1)});
}

// A view column keeps the type of the literal behind it, and a literal an int64 cannot hold is a
// REAL for SQLite: `CREATE VIEW v AS SELECT 99999999999999999999` has a real column, not an
// integer one. Checked against sqlite3 3.51.
TEST_CASE("codegen: CREATE VIEW - column of an integer literal beyond int64 is a double") {
    auto result = generateFull("CREATE VIEW v AS SELECT 99999999999999999999;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    double column_1 = 0.0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(99999999999999999999.0)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"view v: SELECT column 1 has no name; using synthesized field name `column_1`",
                                        cpp26ViewWarning("v", 1)});
}

// A CASE has no type of its own in SQLite: it answers with the value of whichever branch matched,
// and the view field every row reaches holds one type. Taken from the first branch alone, the
// field truncated the wider branches — both columns below were `int64_t` fields — and it disagreed
// with the `case_<R>` generated for that very column, which widens over all of them (card
// 1866790966522808145). The field a column of an integer and a REAL branch lands in is the
// `double` that holds both exactly; a branch only an int64 holds takes the pair to the text that
// keeps both, the same way the `case_<R>` beside it does.
TEST_CASE("codegen: CREATE VIEW - a CASE column is typed over every branch and the ELSE") {
    auto result =
        generateLastOfBatch("CREATE TABLE t (a INTEGER);\n"
                            "CREATE VIEW v AS SELECT CASE WHEN a < 0 THEN 1 ELSE 1.5 END AS x,\n"
                            "                        CASE WHEN a < 0 THEN 1 ELSE 'z' END AS y,\n"
                            "                        CASE WHEN a < 0 THEN 9223372036854775807 ELSE 1.5 END AS z\n"
                            "                 FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    double x = 0.0;\n"
                           "    std::string y;\n"
                           "    std::string z;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(case_<double>().when(c(&T::a) < 0, then(1)).else_(1.5)"
                           ".end(), case_<std::string>().when(c(&T::a) < 0, then(1)).else_(\"z\").end(), "
                           "case_<std::string>().when(c(&T::a) < 0, then(9223372036854775807)).else_(1.5)"
                           ".end()))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// A folded sign makes the int64 minimum an INTEGER, so the field next to a REAL branch is the text
// the `case_<R>` of the same column reads it through, and a second sign makes it a REAL again.
// `typeof(-9223372036854775808)` is integer and `typeof(-(-9223372036854775808))` real in sqlite3
// 3.51. The field used to be a `double` against a `case_<std::string>`.
TEST_CASE("codegen: CREATE VIEW - a CASE branch holding the int64 minimum is an integer branch") {
    auto result =
        generateLastOfBatch("CREATE TABLE t (a INTEGER);\n"
                            "CREATE VIEW v AS SELECT CASE WHEN a < 0 THEN 1.5 WHEN a > 0 THEN -9223372036854775808 END "
                            "AS x,\n"
                            "                        CASE WHEN a < 0 THEN 1.5 ELSE -(-9223372036854775808) END AS y\n"
                            "                 FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<std::string> x;\n"
                           "    double y = 0.0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(case_<std::string>().when(c(&T::a) < 0, then(1.5))"
                           ".when(c(&T::a) > 0, then((-9223372036854775807 - 1))).end(), "
                           "case_<double>().when(c(&T::a) < 0, then(1.5)).else_(-(-9223372036854775808.0)).end()))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// The column type the FROM tables know is what a branch naming one contributes, and an INTEGER
// column holds values a `double` drops, so a column beside a REAL branch reaches the text that
// keeps both. The `case_<R>` of the same column reads the branch through the schema type as well,
// so the two answers agree.
TEST_CASE("codegen: CREATE VIEW - a CASE branch naming a column is as wide as the column") {
    auto result = generateLastOfBatch("CREATE TABLE t (a INTEGER);\n"
                                      "CREATE VIEW v AS SELECT CASE WHEN a < 0 THEN a ELSE 1.5 END AS x FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<std::string> x;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(case_<std::string>().when(c(&T::a) < 0, then(&T::a)).else_(1.5)"
                           ".end())));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// A CASE no branch matches and no ELSE answers is NULL — `SELECT CASE WHEN 0 THEN 1 END` is one —
// and so is a branch spelling a NULL out, so the field holds an optional either way. The
// nullability used to come off the first branch alone as well.
TEST_CASE("codegen: CREATE VIEW - a CASE that can answer NULL is an optional field") {
    auto result = generateLastOfBatch("CREATE TABLE t (a INTEGER NOT NULL);\n"
                                      "CREATE VIEW v AS SELECT CASE WHEN a < 0 THEN a END AS x,\n"
                                      "                        CASE WHEN a < 0 THEN NULL ELSE a END AS y,\n"
                                      "                        CASE WHEN a < 0 THEN a ELSE 0 END AS z FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<int64_t> x;\n"
                           "    std::optional<int64_t> y;\n"
                           "    int64_t z = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(case_<int64_t>().when(c(&T::a) < 0, then(&T::a)).end(), "
                           "case_<int64_t>().when(c(&T::a) < 0, then(nullptr)).else_(&T::a).end(), "
                           "case_<int64_t>().when(c(&T::a) < 0, then(&T::a)).else_(0).end()))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// A field over an expression of a nullable column holds the NULL SQLite answers it with: over a NULL
// `a` and `c`, sqlite3 3.51.0 answers `typeof()` 'null' for `a + 1`, `c || 'x'`, `-a`, `CAST(a AS
// TEXT)`, `a BETWEEN 1 AND 2`, `a IN (1, 2)`, `c LIKE 'x%'` and the CASE with no ELSE alike. Only
// the CASE used to be optional, so the others read that row back as 0, "" and false (card 451).
// `a IS NULL`, `a IS 1` and `coalesce(a, 0)` answer no NULL of their own and stay plain.
TEST_CASE("codegen: CREATE VIEW - a field over an expression of a nullable column is optional") {
    auto result = generateLastOfBatch(
        "CREATE TABLE t (a INTEGER, c TEXT);\n"
        "CREATE VIEW v AS SELECT a + 1 AS p, c || 'x' AS q, CASE WHEN a < 0 THEN 1 END AS r FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<int64_t> p;\n"
                           "    std::optional<std::string> q;\n"
                           "    std::optional<int> r;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(c(&T::a) + 1, c(&T::c) || \"x\", "
                           "case_<int>().when(c(&T::a) < 0, then(1)).end()))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});

    result =
        generateLastOfBatch("CREATE TABLE t (a INTEGER, c TEXT);\n"
                            "CREATE VIEW v AS SELECT -a AS m, CAST(a AS TEXT) AS k, a BETWEEN 1 AND 2 AS bt, "
                            "a IN (1, 2) AS i, c LIKE 'x%' AS l, a IS NULL AS n, a IS 1 AS s, coalesce(a, 0) AS co "
                            "FROM t;");
    REQUIRE(result.code ==
            "struct [[= \"v\"_orm_name]] V {\n"
            "    std::optional<int64_t> m;\n"
            "    std::optional<std::string> k;\n"
            "    std::optional<bool> bt;\n"
            "    std::optional<bool> i;\n"
            "    std::optional<bool> l;\n"
            "    bool n = false;\n"
            "    bool s = false;\n"
            "    int64_t co = 0;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<V>(select(columns((c(0) - c(&T::a)), cast<std::string>(&T::a), between(&T::a, 1, 2), "
            "in(&T::a, {1, 2}), like(&T::c, \"x%\"), is_null(&T::a), is(&T::a, 1), "
            "coalesce(&T::a, 0)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// The same expressions over NOT NULL columns answer no NULL, and their fields stay plain. A
// division is NULL over any operands, `a / 0` is one, and is optional (card 451).
TEST_CASE("codegen: CREATE VIEW - a field over an expression of NOT NULL columns stays plain") {
    auto result =
        generateLastOfBatch("CREATE TABLE t (a INTEGER NOT NULL, c TEXT NOT NULL);\n"
                            "CREATE VIEW v AS SELECT a + 1 AS p, c || 'x' AS q, a > 1 AS g, a / 2 AS d FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int64_t p = 0;\n"
                           "    std::string q;\n"
                           "    bool g = false;\n"
                           "    std::optional<int64_t> d;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(c(&T::a) + 1, c(&T::c) || \"x\", c(&T::a) > 1, "
                           "c(&T::a) / 2))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// A window call is typed by the model a SELECT result column is widened by: sqlite3 3.51.0 answers
// `typeof()` 'integer' for `row_number()`, `rank()`, `dense_rank()` and `ntile(2)` on every row,
// and 'null' for `lag(n)` on the first one although `n` is NOT NULL. `expressionMayBeNull` alone
// took the ranking calls for nullable, and their fields were optional where the same calls in a
// SELECT are no `as_optional` (card 451).
TEST_CASE("codegen: CREATE VIEW - a ranking window call is a plain field and lag an optional one") {
    auto result = generateLastOfBatch(
        "CREATE TABLE t (id INTEGER PRIMARY KEY, n INTEGER NOT NULL);\n"
        "CREATE VIEW w AS SELECT row_number() OVER (ORDER BY id) AS rn, rank() OVER (ORDER BY id) AS rk, "
        "dense_rank() OVER (ORDER BY id) AS dr, ntile(2) OVER (ORDER BY id) AS nt, lag(n) OVER (ORDER BY id) AS lg "
        "FROM t;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    int rn = 0;\n"
                           "    int rk = 0;\n"
                           "    int dr = 0;\n"
                           "    int nt = 0;\n"
                           "    std::optional<int64_t> lg;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(row_number().over(order_by(&T::id)), "
                           "rank().over(order_by(&T::id)), dense_rank().over(order_by(&T::id)), "
                           "ntile(2).over(order_by(&T::id)), lag(&T::n).over(order_by(&T::id))))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 2)});
}

// A BLOB branch beside a non-BLOB one is read through the `std::vector<char>` that reads every
// storage class whole — an `std::string` stops at the first NUL byte a blob holds — and the
// `case_<R>` of the same column names that type too, rather than the two sides parting over it.
TEST_CASE("codegen: CREATE VIEW - a CASE over a BLOB and a non-BLOB branch is read as a BLOB") {
    auto result = generateLastOfBatch("CREATE TABLE t (a INTEGER, b BLOB);\n"
                                      "CREATE VIEW v AS SELECT CASE WHEN a < 0 THEN b ELSE 1 END AS x FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    std::optional<std::vector<char>> x;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(case_<std::vector<char>>().when(c(&T::a) < 0, then(&T::b)).else_(1)"
                           ".end())));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

TEST_CASE("codegen: view column-type warning carries a source location to underline") {
    // `id` sits at line 1, column 25 of the SQL and is 2 characters long.
    auto result = generateFull("CREATE VIEW v AS SELECT id FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: type of column `id` could not be inferred; defaulting to int", SourceLocation{1, 25}, 2},
                cpp26ViewWarning("v", 1)});
}

// A location and a length count characters, not the bytes they take. SQLite takes non-ASCII in a
// bare identifier as readily as in a quoted one, so a view named `«ü»` — six bytes, three
// characters — must not shift the columns reported for what follows it, and a consumer holding
// the SQL as text underlines exactly `id` and `name`.
TEST_CASE("codegen: a non-ASCII view name does not shift the columns it is followed by") {
    auto result = generateFull("CREATE VIEW «ü» AS SELECT id, name FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view «ü»: type of column `id` could not be inferred; defaulting to int", SourceLocation{1, 27}, 2},
                {"view «ü»: type of column `name` could not be inferred; defaulting to std::string",
                 SourceLocation{1, 31},
                 4},
                cpp26ViewWarning("«ü»", 1)});
}

// The length is measured the same way: `ключ` is four characters written with eight bytes, and
// underlining eight of them would run past the column the message is about.
TEST_CASE("codegen: a non-ASCII column is underlined for as many characters as it is written with") {
    auto result = generateFull("CREATE VIEW v AS SELECT ключ FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: column `ключ` is not a C++ identifier; the member holding it is named "
                 "`u043Au043Bu044Eu0447`, and a view is mapped with the names of its members, so the column is named "
                 "that in the mapping too",
                 SourceLocation{1, 25},
                 4},
                {"view v: type of column `ключ` could not be inferred; defaulting to int", SourceLocation{1, 25}, 4},
                cpp26ViewWarning("v", 1)});
}

// The opening keywords are underlined as the source spells them, not as the message spells them
// back: SQLite takes any whitespace between CREATE and VIEW, and a consumer draws the underline
// along one line, so a statement broken across lines underlines what stands on the first one.
TEST_CASE("codegen: CREATE VIEW split across two lines underlines CREATE alone") {
    auto result = generateFull("CREATE\nVIEW v AS SELECT id FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: type of column `id` could not be inferred; defaulting to int", SourceLocation{2, 18}, 2},
                cpp26ViewWarning("v", 1, 6)});
}

TEST_CASE("codegen: CREATE VIEW written with two spaces underlines both keywords") {
    auto result = generateFull("CREATE  VIEW v AS SELECT id FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: type of column `id` could not be inferred; defaulting to int", SourceLocation{1, 26}, 2},
                cpp26ViewWarning("v", 1, 12)});
}

TEST_CASE("codegen: CREATE TEMP VIEW underlines the three keywords it is written with") {
    auto result = generateFull("CREATE TEMP VIEW v AS SELECT id FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: type of column `id` could not be inferred; defaulting to int", SourceLocation{1, 30}, 2},
                cpp26ViewWarning("v", 1, 16)});
}

// SQLite reads a newline inside a quoted name as part of the name, so the column reference spans
// two lines while its underline runs along the first one.
TEST_CASE("codegen: a view column quoted across two lines underlines its first line") {
    auto result = generateFull("CREATE VIEW v AS SELECT \"a\nb\" FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: column `a\nb` is not a C++ identifier; the member holding it is named `a_b`, and a view is "
                 "mapped with the names of its members, so the column is named that in the mapping too",
                 SourceLocation{1, 25},
                 2},
                {"view v: type of column `a\nb` could not be inferred; defaulting to int", SourceLocation{1, 25}, 2},
                cpp26ViewWarning("v", 1)});
}

// The name the field ends up carrying does not move the underline: it stays on the expression
// whose type could not be inferred, so a view column list longer than the expression it renames
// still underlines the expression.
TEST_CASE("codegen: a view column list renaming a column underlines the column, not the name") {
    auto result = generateFull("CREATE VIEW v(averylongname) AS SELECT id FROM users;");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {"view v: type of column `averylongname` could not be inferred; defaulting to int",
                                    SourceLocation{1, 40},
                                    2},
                                   cpp26ViewWarning("v", 1)});
}

TEST_CASE("codegen: a view column alias underlines the aliased column, not the alias") {
    auto result = generateFull("CREATE VIEW v AS SELECT id AS averylongalias FROM users;");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {"view v: type of column `averylongalias` could not be inferred; defaulting to int",
                                    SourceLocation{1, 25},
                                    2},
                                   cpp26ViewWarning("v", 1)});
}

// The field name a qualified reference gives the view stands nowhere in the SELECT by itself: `id`
// is written after `users.`, and the expression starts at the table name. Underlining the name's
// length from there would cover text the message is not about, so the warning carries no span.
TEST_CASE("codegen: a view column-type warning over a qualified reference is left unanchored") {
    auto result = generateFull("CREATE VIEW v AS SELECT users.id FROM users;");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"view v: type of column `id` could not be inferred; defaulting to int"},
                                        cpp26ViewWarning("v", 1)});
}

TEST_CASE("codegen: targeting C++26 drops the reflection-not-supported view warning") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 26;
    auto result = generateWithPolicy("CREATE VIEW v AS SELECT id FROM users;", policy);
    // Only the column-type inference warning remains; the C++26 gate warning is gone.
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: type of column `id` could not be inferred; defaulting to int", SourceLocation{1, 25}, 2}});
}

// A view body is stored, not compiled, so SQLite accepts a hex literal in it that it refuses in a
// query of its own; `SELECT * FROM v` is then `Error: in prepare, hex literal too big`. C++ has no
// literal for the value, so the view cannot be generated — but the statement is not an error, and
// the rest of a schema holding it still generates. Checked against sqlite3 3.51.
// A view column computed with a call whose result type the generated code spells out is read back
// as that very type, so the field the view struct declares for it has to be that type too: the
// select and the struct stand in one `make_view<V>(select(…))`, and the two answers come out of
// the same function. A call the generated code spells no type for keeps the field its first
// argument gives it, which is where every other such call stays. A constant among the arguments
// keeps the NULL out, so `coalesce(b, 1)` holds none.
TEST_CASE("codegen: a view column over a call with a spelled result type takes that type") {
    const auto result = generateLastOfBatch(
        "CREATE TABLE t(i INTEGER, r REAL, b TEXT, bl BLOB);\n"
        "CREATE VIEW v AS SELECT coalesce(i, r) AS c1, coalesce(b, 1) AS c2, coalesce(bl, i) AS c3, "
        "coalesce(i, r + 1) AS c4 FROM t;");
    REQUIRE(result.code ==
            "struct [[= \"v\"_orm_name]] V {\n"
            "    std::optional<std::string> c1;\n"
            "    std::string c2;\n"
            "    std::optional<std::vector<char>> c3;\n"
            "    std::optional<int64_t> c4;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<V>(select(columns(coalesce<std::string>(&T::i, &T::r), coalesce<std::string>(&T::b, 1), "
            "coalesce<std::vector<char>>(&T::bl, &T::i), coalesce(&T::i, c(&T::r) + 1)))));");

    // The field is read back through that spelled type, so the column carries the same report a
    // SELECT result column does, named by the field and anchored at the call in the view's body.
    // The fourth column spells no type at all — its second argument is an expression sqlite_orm
    // types out of what it is built over — so it reports nothing.
    const auto columnReport = [](std::string_view field,
                                 std::string_view resultType,
                                 std::string_view first,
                                 std::string_view second,
                                 size_t column) {
        const bool blob = resultType == "std::vector<char>";
        return CodegenWarning{"view v: column `" + std::string(field) + "` computed with `coalesce` comes back as " +
                                  (blob ? "bytes" : "text") +
                                  ": sqlite_orm types the call as the common C++ type of its arguments, and " +
                                  std::string(first) + " next to " + std::string(second) +
                                  " has none, so the call is generated as `coalesce<" + std::string(resultType) +
                                  ">(…)` — a number comes back as " +
                                  (blob ? "the bytes of its digits" : "its digits") +
                                  ". Spell the result type the call answers with where it is known",
                              SourceLocation{2, column},
                              8};
    };
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                columnReport("c1",
                             "std::string",
                             "a column typed `std::optional<int64_t>`",
                             "a column typed `std::optional<double>`",
                             25),
                columnReport("c2", "std::string", "a column typed `std::optional<std::string>`", "an `int`", 47),
                columnReport("c3",
                             "std::vector<char>",
                             "a column typed `std::optional<std::vector<char>>`",
                             "a column typed `std::optional<int64_t>`",
                             69),
                {"CREATE VIEW v: sqlite_orm views use C++26 reflection (make_view + [[= \"…\"_orm_name]]); this code "
                 "requires C++26 and will not compile under the selected C++ standard",
                 SourceLocation{2, 1},
                 11}});
}

// NULLIF answers with its first argument or with NULL, so the field of a view column computed with
// one over arguments without a common type is the first argument's type, just as the call spells
// it — not the text the two arguments would fold to.
TEST_CASE("codegen: a view column over NULLIF takes the type of its first argument") {
    const auto result = generateLastOfBatch(
        "CREATE TABLE t(i INTEGER, r REAL, b TEXT);\n"
        "CREATE VIEW v AS SELECT nullif(i, r) AS c1, nullif(r, b) AS c2, nullif(b, i) AS c3 FROM t;");
    REQUIRE(result.code ==
            "struct [[= \"v\"_orm_name]] V {\n"
            "    std::optional<int64_t> c1;\n"
            "    std::optional<double> c2;\n"
            "    std::optional<std::string> c3;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<V>(select(columns(nullif<int64_t>(&T::i, &T::r), nullif<double>(&T::r, &T::b), "
            "nullif<std::string>(&T::b, &T::i)))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CREATE VIEW v: sqlite_orm views use C++26 reflection (make_view + [[= \"…\"_orm_name]]); this code "
                 "requires C++26 and will not compile under the selected C++ standard",
                 SourceLocation{2, 1},
                 11}});
}

// A scalar MAX or MIN is generated with its first argument cast to the common number of its
// arguments, and the field of a view column computed with one is that same type: typed by the
// first argument, `max(i > 1, i)` was a `bool` field (card 625).
TEST_CASE("codegen: a view column over a scalar max or min takes the common number of its arguments") {
    const auto result =
        generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL);\n"
                            "CREATE VIEW v AS SELECT max(i > 1, i) AS c1, min(i, r) AS c2, max(r, i) AS c3 FROM t;");
    REQUIRE(result.code ==
            "struct [[= \"v\"_orm_name]] V {\n"
            "    std::optional<int64_t> c1;\n"
            "    std::optional<double> c2;\n"
            "    std::optional<double> c3;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<V>(select(columns(max(cast<int64_t>(c(&T::i) > 1), &T::i), min(cast<double>(&T::i), &T::r), "
            "max(&T::r, &T::i)))));");
}

TEST_CASE("codegen: CREATE VIEW - a hex literal too big leaves the view ungenerated") {
    auto result = generateFull("CREATE VIEW v AS SELECT 0x10000000000000000;");
    REQUIRE(result.code == "/* CREATE VIEW v — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CREATE VIEW v uses 0x10000000000000000, too big for a signed 64-bit integer: SQLite stores the view "
                 "but refuses every query against it, and C++ has no literal for it, so the view is not generated"}});
    REQUIRE(result.errors.empty());
}

// A view body is written into the schema as text, so a BLOB literal in it is the defect a table
// clause has (see `codegen: sqlite_orm writes a BLOB in a DDL clause as its bytes rather than as
// hex`): the CREATE VIEW SQLite is handed either carries a different value or no token at all.
TEST_CASE("codegen: CREATE VIEW - a BLOB literal leaves the view ungenerated") {
    auto result = generateFull("CREATE VIEW v AS SELECT x'0102';");
    REQUIRE(result.code == "/* CREATE VIEW v — not supported for sqlite_orm */");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{{"CREATE VIEW v uses " + kDdlBlobLiteralReason("x'0102'") +
                                                            ", so the view is not generated"}});
    REQUIRE(result.errors.empty());
}

// The card's own repro: two column names of two characters each, four bytes each. Rewritten byte
// by byte they would both come out as four underscores — one field declared twice, a header no
// compiler takes — so the rewriting counts characters, and each name keeps a field of its own.
TEST_CASE("codegen: CREATE VIEW - non-ASCII column names become fields of their own") {
    auto result = generateFull("CREATE VIEW v AS SELECT üü, ää FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int u00FCu00FC = 0;\n"
                           "    int u00E4u00E4 = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(&T::u00FCu00FC, &T::u00E4u00E4))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: column `üü` is not a C++ identifier; the member holding it is named `u00FCu00FC`, and a "
                 "view is mapped with the names of its members, so the column is named that in the mapping too",
                 SourceLocation{1, 25},
                 2},
                {"view v: type of column `üü` could not be inferred; defaulting to int", SourceLocation{1, 25}, 2},
                {"view v: column `ää` is not a C++ identifier; the member holding it is named `u00E4u00E4`, and a "
                 "view is mapped with the names of its members, so the column is named that in the mapping too",
                 SourceLocation{1, 29},
                 2},
                {"view v: type of column `ää` could not be inferred; defaulting to int", SourceLocation{1, 29}, 2},
                cpp26ViewWarning("v", 1)});
}

// A field is named by the view's own column list before anything else, so that is the name the
// warning is about and the text it underlines.
TEST_CASE("codegen: CREATE VIEW - a name from the view's column list is underlined there") {
    auto result = generateFull("CREATE VIEW v(üü, ää) AS SELECT a, b FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int u00FCu00FC = 0;\n"
                           "    int u00E4u00E4 = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(&T::a, &T::b))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: column `üü` is not a C++ identifier; the member holding it is named `u00FCu00FC`, and a "
                 "view is mapped with the names of its members, so the column is named that in the mapping too",
                 SourceLocation{1, 15},
                 2},
                {"view v: type of column `üü` could not be inferred; defaulting to int", SourceLocation{1, 33}, 1},
                {"view v: column `ää` is not a C++ identifier; the member holding it is named `u00E4u00E4`, and a "
                 "view is mapped with the names of its members, so the column is named that in the mapping too",
                 SourceLocation{1, 19},
                 2},
                {"view v: type of column `ää` could not be inferred; defaulting to int", SourceLocation{1, 36}, 1},
                cpp26ViewWarning("v", 1)});
}

// Two aliases C++ spells the same way are one field declared twice, which is the view's struct not
// compiling at all; the warning is anchored at the alias that lands on the field second.
TEST_CASE("codegen: CREATE VIEW - two aliases mapped to one field are reported") {
    auto result = generateFull("CREATE VIEW v AS SELECT a AS \"x y\", b AS \"x-y\" FROM t;");
    REQUIRE(result.code == "struct [[= \"v\"_orm_name]] V {\n"
                           "    int x_y = 0;\n"
                           "    int x_y = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<V>(select(columns(&T::a, &T::b))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view v: column `x y` is not a C++ identifier; the member holding it is named `x_y`, and a view is "
                 "mapped with the names of its members, so the column is named that in the mapping too",
                 SourceLocation{1, 30},
                 5},
                {"view v: type of column `x y` could not be inferred; defaulting to int", SourceLocation{1, 25}, 1},
                {"view v: columns `x y` and `x-y` are both named `x_y` in C++; the generated struct declares that "
                 "member twice and does not compile",
                 SourceLocation{1, 42},
                 5},
                {"view v: type of column `x-y` could not be inferred; defaulting to int", SourceLocation{1, 37}, 1},
                cpp26ViewWarning("v", 1)});
}

// A view's name reaches C++ only through the struct's `[[= "…"_orm_name]]` annotation, a string
// literal in which a backslash is an escape.
TEST_CASE("codegen: CREATE VIEW - a name holding a backslash is escaped in the annotation") {
    auto result = generateFull("CREATE VIEW \"v\\w\" AS SELECT id FROM users;");
    REQUIRE(result.code == "struct [[= \"v\\\\w\"_orm_name]] VW {\n"
                           "    int id = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<VW>(select(&Users::id)));");
}

// A view field over a call is typed by the name the call is made of, and the name is looked up in
// the one place built-ins are recorded — the form registry — rather than in a list of its own.
// The field types used to come from such a list, which knew `concat` and `unixepoch` while the
// validator did not, so the very SELECT the view was made of generated those calls as user-defined
// functions. `unixepoch()` is an INTEGER in SQLite (`typeof(unixepoch())` is 'integer' on sqlite3
// 3.51.0) and declared `sqlite_int64` in sqlite_orm, so its field is an `int64_t` and not the
// `double` the old list said; `if()` is IIF under the name SQLite 3.48 added, so it is typed by its
// first branch the way IIF is; the hyperbolic functions answer a REAL like the rest of the math
// functions, which the old list had left out. A call SQLite can answer NULL over arguments that
// hold none is an optional field, as `expressionMayBeNull` answers for a SELECT result column:
// `unhex('zz')` and `acosh(0)` are NULL, and so is a `median` over no row; `unixepoch()` is a call
// outside the lists of the ones that only propagate a NULL argument (card 451).
TEST_CASE("codegen: CREATE VIEW - a field over a built-in call is typed by the registry's row for it") {
    const auto result = generateLastOfBatch(
        "CREATE TABLE t(i INTEGER NOT NULL, b TEXT NOT NULL);\n"
        "CREATE VIEW v AS SELECT concat(b, i) AS c1, unixepoch() AS c2, octet_length(b) AS c3, unhex(b) AS c4, "
        "median(i) AS c5, if(i, b, 'x') AS c6, acosh(i) AS c7 FROM t;");
    REQUIRE(result.code ==
            "struct [[= \"v\"_orm_name]] V {\n"
            "    std::string c1;\n"
            "    std::optional<int64_t> c2;\n"
            "    int c3 = 0;\n"
            "    std::optional<std::vector<char>> c4;\n"
            "    std::optional<double> c5;\n"
            "    std::string c6;\n"
            "    std::optional<double> c7;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<V>(select(columns(concat(&T::b, &T::i), unixepoch(), octet_length(&T::b), unhex(&T::b), "
            "median(&T::i), if_(&T::i, &T::b, \"x\"), sqlite_orm::acosh(&T::i)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("v", 2)});
}

// A double-quoted name nothing in the view's FROM declares is a string literal for SQLite (card
// 465), and the field holding it is typed as one: sqlite3 3.51.0 answers `typeof(k)` with 'text'
// for each view below. The field used to be left to the `int` default with a warning, and read the
// text back as 0. A view with no FROM at all declares nothing either.
TEST_CASE("codegen: CREATE VIEW - a field over a double-quoted name no source declares is a string") {
    auto result = generateLastOfBatch("CREATE TABLE t (v INTEGER);\nCREATE VIEW w AS SELECT \"abc\" AS k FROM t;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::string k;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(\"abc\", from<T>())));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 2)});

    result = generateLastOfBatch("CREATE VIEW w AS SELECT \"abc\" AS k, upper(\"abc\") AS u;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::string k;\n"
                           "    std::string u;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(\"abc\", upper(\"abc\")))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 1)});

    // An alias of the result list is no name the result list itself sees: sqlite3 answers 1|a.
    result = generateLastOfBatch("CREATE TABLE t (v INTEGER);\nCREATE VIEW w AS SELECT 1 AS a, \"a\" AS b FROM t;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    int64_t a = 0;\n"
                           "    std::string b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(1, \"a\"), from<T>())));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 2)});
}

// What SQLite resolves stays a column, and the field is typed by it: a name the FROM declares, a
// name a source the batch never declared may declare.
TEST_CASE("codegen: CREATE VIEW - a field over a double-quoted name SQLite resolves stays a column") {
    auto result = generateLastOfBatch("CREATE TABLE t (v INTEGER NOT NULL);\n"
                                      "CREATE VIEW w AS SELECT \"v\" AS k FROM t;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    int64_t k = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(&T::v)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 2)});

    result = generateLastOfBatch("CREATE VIEW w AS SELECT \"abc\" AS k FROM nowhere;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    int k = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(&Nowhere::abc)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"view w: type of column `k` could not be inferred; defaulting to int", SourceLocation{1, 25}, 5},
                cpp26ViewWarning("w", 1)});
}

// The right side of a LEFT JOIN is NULL in a row with no match whatever its table declares, so a
// field over a NOT NULL column of it is optional (card 675); the left side keeps the type its table
// says, and so does a COALESCE or an IFNULL with an argument that holds no NULL — the idiom that
// keeps the NULL of such a row out. Over the right side alone it is NULL there all the same.
TEST_CASE("codegen: CREATE VIEW - a field over a NOT NULL column of a LEFT JOIN is optional") {
    constexpr std::string_view tables =
        "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER NOT NULL);\n"
        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL);\n";
    auto result = generateLastOfBatch(std::string(tables) +
                                      "CREATE VIEW w AS SELECT t.a, u.x, y FROM t LEFT JOIN u ON u.id = t.a;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    int64_t a = 0;\n"
                           "    std::optional<int64_t> x;\n"
                           "    std::optional<std::string> y;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(&T::a, &U::x, &U::y), "
                           "left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 3)});

    result = generateLastOfBatch(std::string(tables) + "CREATE VIEW w AS SELECT u.y FROM u LEFT JOIN t ON t.a = u.id;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::string y;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(&U::y, left_join<T>(on(c(&T::a) == &U::id)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 3)});

    result = generateLastOfBatch(std::string(tables) +
                                 "CREATE VIEW w AS SELECT coalesce(u.y, 'z') AS k, ifnull(u.x, 0) AS m, "
                                 "coalesce(u.y, u.y) AS n FROM t LEFT JOIN u ON u.id = t.a;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::string k;\n"
                           "    int64_t m = 0;\n"
                           "    std::optional<std::string> n;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(coalesce(&U::y, \"z\"), ifnull(&U::x, 0), "
                           "coalesce(&U::y, &U::y)), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 3)});
}

// A star over the right side of a LEFT JOIN, `u.*` or a bare `*`, gave the fields of `u` the types
// its table declares, and the view read a row with no match back as 0 and "" (card 715): every one
// of them is optional. The left side and an inner join keep the types.
TEST_CASE("codegen: CREATE VIEW - the fields of a star over the right side of a LEFT JOIN are optional") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER NOT NULL);\n"
                                        "CREATE TABLE u(k INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL);\n";
    auto result = generateLastOfBatch(std::string(tables) +
                                      "CREATE VIEW w AS SELECT t.*, z.* FROM t LEFT JOIN u AS z ON z.k = t.a;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::optional<int64_t> id;\n"
                           "    int64_t a = 0;\n"
                           "    std::optional<int64_t> k;\n"
                           "    std::optional<int64_t> x;\n"
                           "    std::optional<std::string> y;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(asterisk<T>(), alias_column<alias_a<U>>(&U::k), "
                           "alias_column<alias_a<U>>(&U::x), alias_column<alias_a<U>>(&U::y)), "
                           "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::k) == &T::a)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 3)});

    result = generateLastOfBatch(std::string(tables) + "CREATE VIEW w AS SELECT * FROM t LEFT JOIN u ON u.k = t.a;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::optional<int64_t> id;\n"
                           "    int64_t a = 0;\n"
                           "    std::optional<int64_t> k;\n"
                           "    std::optional<int64_t> x;\n"
                           "    std::optional<std::string> y;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(columns(&T::id, &T::a, &U::k, &U::x, &U::y), "
                           "left_join<U>(on(c(&U::k) == &T::a)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 3)});

    result = generateLastOfBatch(std::string(tables) + "CREATE VIEW w AS SELECT u.* FROM t JOIN u ON u.k = t.a;");
    REQUIRE(result.code == "struct [[= \"w\"_orm_name]] W {\n"
                           "    std::optional<int64_t> k;\n"
                           "    int64_t x = 0;\n"
                           "    std::string y;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_view<W>(select(asterisk<U>(), join<U>(on(c(&U::k) == &T::a)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{cpp26ViewWarning("w", 3)});
}
