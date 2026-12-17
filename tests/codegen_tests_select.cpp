#include "codegen_tests_common.hpp"

#include <sqlite2orm/process.h>

#include <algorithm>

namespace {

    /** Must match `kCommentCpp20ColumnAliases` in codegen.cpp (C++20 `_col` aliases). */
    const char* const kExpectedCpp20ColumnAliasComment =
        "C++20 literal column aliases (`orm_column_alias`, string literal `_col`) require sqlite_orm to be "
        "built with the preprocessor macro SQLITE_ORM_WITH_CPP20_ALIASES defined. Your project may enable "
        "that via CMake target_compile_definitions, compiler `-D`, a config header, or any other suitable "
        "mechanism.";

    /** Must match `kCommentAliasedFromSources` in codegen_utils.cpp. */
    const std::string kAliasedFromSourcesComment =
        "A select over aliased FROM sources names them with `from<...>()`: left to itself sqlite_orm "
        "builds the FROM out of the recordsets the arguments mention, and the two forms that would "
        "stand for such a source there drop its alias — `cross_join<alias_b<T>>()` serializes as a "
        "plain `CROSS JOIN \"t\"` (only a join carrying an ON writes an alias out), and "
        "`count<alias_a<T>>()` names no table at all. The named list is the same FROM the SQL wrote, "
        "in the same order, a comma between two sources reading as the CROSS JOIN it stands for.";

}  // namespace

TEST_CASE("codegen: SELECT * FROM table") {
    REQUIRE(generateFull("SELECT * FROM users") ==
            CodeGenResult{"auto rows = storage.get_all<Users>();", {apiLevelStarSelectDp(1, "Users", "")}, {}});
}

TEST_CASE("codegen: SELECT table.* FROM table") {
    auto result = generate("SELECT users.* FROM users");
    REQUIRE(result == "auto rows = storage.select(asterisk<Users>());");
}

TEST_CASE("codegen: SELECT table.* with WHERE") {
    auto result = generate("SELECT users.* FROM users WHERE id = 1");
    REQUIRE(result == "auto rows = storage.select(asterisk<Users>(), where(c(&Users::id) == 1));");
}

TEST_CASE("codegen: SELECT column and table.*") {
    auto result = generate("SELECT id, users.* FROM users");
    REQUIRE(result == "auto rows = storage.select(columns(&Users::id, asterisk<Users>()));");
}

TEST_CASE("codegen: SELECT DISTINCT table.*") {
    auto result = generate("SELECT DISTINCT users.* FROM users");
    REQUIRE(result == "auto rows = storage.select(distinct(asterisk<Users>()));");
}

TEST_CASE("codegen: SELECT schema.table.* generates asterisk with warning") {
    auto result = generateFull("SELECT main.users.* FROM users");
    REQUIRE(result.code == "auto rows = storage.select(asterisk<Users>());");
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            "schema-qualified SELECT result column main.users.* is not represented in sqlite_orm; generated code uses "
            "asterisk<Users>() (table type only)"});
}

TEST_CASE("codegen: SELECT column via FROM table alias") {
    auto result = generate("SELECT u.name FROM users u");
    REQUIRE(result == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name));");
}

TEST_CASE("codegen: SELECT t.* FROM table alias uses asterisk with alias type") {
    auto result = generate("SELECT t.* FROM users t");
    REQUIRE(result == "auto rows = storage.select(asterisk<alias_a<Users>>());");
}

// The comma names both sources: `cross_join<alias_b<Users>>()` serializes as a plain
// `CROSS JOIN "users"`, sqlite_orm writing an alias out only for a join that carries an ON.
TEST_CASE("codegen: self-join with aliases") {
    auto result = generate("SELECT a.name, b.name FROM users a, users b");
    REQUIRE(result == "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::name), "
                      "alias_column<alias_b<Users>>(&Users::name)), from<alias_a<Users>, alias_b<Users>>());");
}

TEST_CASE("codegen: SELECT column via FROM table alias C++20 style") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT u.name FROM users u", pol);
    REQUIRE(result.code == "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                           "auto rows = storage.select(u->*&Users::name);");
}

// A quoted alias or one in another case is the same name to SQLite (sqlite3 3.51.0), and the
// column it qualifies is read through the alias rather than through a struct `U` no one declares.
TEST_CASE("codegen: SELECT column via a FROM alias spelled otherwise than its qualifier") {
    REQUIRE(generate("SELECT u.name FROM users AS \"u\"") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name));");
    REQUIRE(generate("SELECT u.name FROM users AS 'u'") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name));");
    REQUIRE(generate("SELECT \"U\".name FROM users u") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name));");
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    REQUIRE(generateWithPolicy("SELECT U.name FROM users AS \"u\"", pol).code ==
            "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
            "auto rows = storage.select(u->*&Users::name);");
}

// Two sources whose aliases differ only in case or quotes are two sources to SQLite: sqlite3 3.51.0
// takes `FROM users AS u, orders AS U` (count(*) over two users and one order is 2) as long as no
// column they both have is qualified with the name. Each source keeps its own alias; a qualified
// column is the one source's that declares it (`u.name` reads users), and one both declare is what
// SQLite refuses — "ambiguous column name: u.id" — so the code says so.
TEST_CASE("codegen: FROM sources whose aliases name each other keep an alias each") {
    const std::string schema = "CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT); "
                               "CREATE TABLE orders(id INTEGER PRIMARY KEY, user_id INTEGER, amount INTEGER);\n";
    const auto comma = generateLastOfBatch(schema + "SELECT count(*) FROM users AS u, orders AS U");
    REQUIRE(comma.code ==
            "auto rows = storage.select(count<alias_a<Users>>(), from<alias_a<Users>, alias_b<Orders>>());");
    REQUIRE(comma.warnings.empty());
    const auto join = generateLastOfBatch(schema + "SELECT count(*) FROM users AS u JOIN orders AS \"U\" ON 1");
    REQUIRE(join.code == "auto rows = storage.select(count<alias_a<Users>>(), from<alias_a<Users>>(), "
                         "join<alias_b<Orders>>(on(1)));");
    REQUIRE(join.warnings.empty());
    const auto unqualified = generateLastOfBatch(schema + "SELECT name FROM users AS u, orders AS U");
    REQUIRE(unqualified.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
                                "from<alias_a<Users>, alias_b<Orders>>());");
    REQUIRE(unqualified.warnings.empty());
    const auto declaredByOne = generateLastOfBatch(schema + "SELECT u.name, U.amount FROM users AS u, orders AS 'U'");
    REQUIRE(declaredByOne.code ==
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::name), "
            "alias_column<alias_b<Orders>>(&Orders::amount)), from<alias_a<Users>, alias_b<Orders>>());");
    REQUIRE(declaredByOne.warnings.empty());
    const auto ambiguous = generateLastOfBatch(schema + "SELECT u.id FROM users AS u, orders AS U");
    REQUIRE(ambiguous.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), "
                              "from<alias_a<Users>, alias_b<Orders>>());");
    REQUIRE(ambiguous.warnings == std::vector<CodegenWarning>{CodegenWarning{
                                      "SQLite reports ambiguous column name: u.id — more than one source of the FROM "
                                      "is named u",
                                      SourceLocation{2, 8},
                                      4}});
}

TEST_CASE("codegen: SELECT t.* FROM alias C++20 style") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT t.* FROM users t", pol);
    REQUIRE(result.code == "constexpr orm_table_alias auto t = \"t\"_alias.for_<Users>();\n"
                           "auto rows = storage.select(asterisk<t>());");
}

TEST_CASE("codegen: C++20 table alias reused in a subquery is declared once") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT u.name FROM users u WHERE u.id IN (SELECT u.id FROM users u)", pol);
    REQUIRE(result.code ==
            "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
            "auto rows = storage.select(u->*&Users::name, where(in(u->*&Users::id, select(u->*&Users::id))));");
}

TEST_CASE("codegen: self-join C++20 style") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT a.name, b.name FROM users a, users b", pol);
    REQUIRE(result.code == "constexpr orm_table_alias auto a = \"a\"_alias.for_<Users>();\n"
                           "constexpr orm_table_alias auto b = \"b\"_alias.for_<Users>();\n"
                           "auto rows = storage.select(columns(a->*&Users::name, b->*&Users::name), from<a, b>());");
}

TEST_CASE("codegen: table_alias_style decision point present when alias used") {
    auto result = generateFull("SELECT u.name FROM users u");
    bool hasDp = false;
    for (const auto& dp: result.decisionPoints) {
        if (dp.category == "table_alias_style") {
            hasDp = true;
        }
    }
    REQUIRE(hasDp);
}

TEST_CASE("codegen: SELECT with FROM schema qualifier warns") {
    REQUIRE(generateFull("SELECT name FROM main.users") ==
            CodeGenResult{"auto rows = storage.select(&Users::name);",
                          {columnRefStyleDp(1, "&Users::name")},
                          std::vector<CodegenWarning>{
                              "FROM clause schema qualifier 'main' for table 'users' is not represented in sqlite_orm "
                              "mapping"}});
}

TEST_CASE("codegen: comma-separated FROM is cross join") {
    REQUIRE(generateFull("SELECT * FROM users, posts") ==
            CodeGenResult{"auto rows = storage.get_all<Users>(cross_join<Posts>());",
                          {apiLevelStarSelectDp(1, "Users", "cross_join<Posts>()")},
                          {joinStarWarning(SourceLocation{1, 1}, 26)}});
}

TEST_CASE("codegen: INNER JOIN ON") {
    REQUIRE(generate("SELECT * FROM users INNER JOIN posts ON users.id = posts.user_id") ==
            "auto rows = storage.get_all<Users>(inner_join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
}

TEST_CASE("codegen: LEFT JOIN and JOIN plain") {
    REQUIRE(generate("SELECT * FROM users LEFT JOIN posts ON users.id = posts.user_id") ==
            "auto rows = storage.get_all<Users>(left_join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
    REQUIRE(generate("SELECT * FROM users JOIN posts ON users.id = posts.user_id") ==
            "auto rows = storage.get_all<Users>(join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
}

TEST_CASE("codegen: JOIN ON merges expr_style decision point with is_equal alternative") {
    std::vector<DecisionPoint> joinDps;
    joinDps.push_back(apiLevelStarSelectDp(1, "Users", "left_join<Posts>(on(c(&Users::id) == &Posts::user_id))"));
    auto onExpr = expectedBinaryLeaf("&Users::id", "&Posts::user_id", " == ", "is_equal", 2);
    joinDps.insert(joinDps.end(), onExpr.decisionPoints.begin(), onExpr.decisionPoints.end());
    REQUIRE(generateFull("SELECT * FROM users LEFT JOIN posts ON users.id = posts.user_id") ==
            CodeGenResult{"auto rows = storage.get_all<Users>(left_join<Posts>(on(c(&Users::id) == &Posts::user_id)));",
                          std::move(joinDps),
                          {joinStarWarning(SourceLocation{1, 1}, 63)}});
}

TEST_CASE("codegen: parenthesized join in FROM") {
    REQUIRE(generate("SELECT * FROM (t1 INNER JOIN t2 ON t1.id = t2.t1_id)") ==
            "auto rows = storage.get_all<T1>(inner_join<T2>(on(c(&T1::id) == &T2::t1_id)));");
}

TEST_CASE("codegen: joins nested in parentheses in FROM") {
    REQUIRE(generate("SELECT * FROM ((t1 INNER JOIN t2 ON t1.id = t2.t1_id) JOIN t3 ON t3.id = t2.id)") ==
            "auto rows = storage.get_all<T1>(inner_join<T2>(on(c(&T1::id) == &T2::t1_id)), "
            "join<T3>(on(c(&T3::id) == &T2::id)));");
}

TEST_CASE("codegen: parentheses around a single source after LEFT JOIN") {
    REQUIRE(generate("SELECT * FROM t LEFT JOIN (u) ON t.a = u.a") ==
            "auto rows = storage.get_all<T>(left_join<U>(on(c(&T::a) == &U::a)));");
    REQUIRE(generate("SELECT * FROM t LEFT JOIN ((u)) ON t.a = u.a") ==
            "auto rows = storage.get_all<T>(left_join<U>(on(c(&T::a) == &U::a)));");
}

TEST_CASE("codegen: LEFT OUTER JOIN CROSS JOIN NATURAL JOIN") {
    REQUIRE(generate("SELECT * FROM users LEFT OUTER JOIN posts ON users.id = posts.user_id") ==
            "auto rows = storage.get_all<Users>(left_outer_join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
    REQUIRE(generate("SELECT * FROM users CROSS JOIN posts") ==
            "auto rows = storage.get_all<Users>(cross_join<Posts>());");
    REQUIRE(generate("SELECT * FROM users NATURAL JOIN posts") ==
            "auto rows = storage.get_all<Users>(natural_join<Posts>());");
}

// SQLite reads a constraint after CROSS JOIN the way it reads one after JOIN, and answers the
// rows the constraint keeps; `cross_join_t` carries no constraint at all, so the ON is generated
// as the plain join whose form takes one. The rows are the same — a CROSS JOIN differs from a
// JOIN only in that SQLite will not reorder the tables — and that difference is what the warning
// is about.
TEST_CASE("codegen: CROSS JOIN ON generates the constraint") {
    auto result = generateFull("SELECT * FROM users CROSS JOIN posts ON users.id = posts.user_id");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                joinStarWarning(SourceLocation{1, 1}, 64),
                CodegenWarning{"CROSS JOIN carrying a constraint has no sqlite_orm form; generated join<Posts>(...) "
                               "answers the same rows, but leaves SQLite free to reorder the join",
                               SourceLocation{1, 41},
                               24}});
}

// The query the card was written from: sqlite3 answers the three rows the ON keeps, where the
// cartesian product of the two tables is nine.
TEST_CASE("codegen: CROSS JOIN ON over aliased sources generates the constraint") {
    auto result = generateFull("SELECT a.name FROM users a CROSS JOIN orders b ON a.id = b.uid ORDER BY a.id");
    REQUIRE(result.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
                           "join<alias_b<Orders>>(on(alias_column<alias_a<Users>>(&Users::id) == "
                           "alias_column<alias_b<Orders>>(&Orders::uid))), "
                           "order_by(alias_column<alias_a<Users>>(&Users::id)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"CROSS JOIN carrying a constraint has no sqlite_orm form; generated "
                               "join<alias_b<Orders>>(...) answers the same rows, but leaves SQLite free to reorder "
                               "the join",
                               SourceLocation{1, 51},
                               12}});
}

// A comma is a join operator of its own, and SQLite takes a constraint after it too. It is the
// one spelling of `crossJoin` that `join<T>(...)` translates exactly: a comma raises no
// reordering barrier — measured on sqlite3 3.51.0 with EXPLAIN QUERY PLAN, `FROM big, small ON
// big.x = small.y` searches the indexed table just as `JOIN` does, where `CROSS JOIN` scans both
// tables in the order written — so there is nothing to warn about, and the empty list below is
// what says we do not tell the caller his query became worse than he wrote it.
TEST_CASE("codegen: comma join ON generates the constraint") {
    auto result = generateFull("SELECT * FROM users, posts ON users.id = posts.user_id");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 1}, 54)});
}

// `cross_join<alias_b<T>>()` writes a plain `CROSS JOIN "t"`, so an aliased source after a comma
// is joined by the form that writes its alias, `join<alias_b<T>>(on(true))` — the same rows and,
// like the comma, no reordering barrier, so nothing to warn about (card 490).
TEST_CASE("codegen: an aliased comma source after a JOIN is joined with its alias") {
    auto result = generateFull("SELECT d.body FROM t JOIN u ON t.n = u.m, docs d");
    REQUIRE(result.code == "auto rows = storage.select(alias_column<alias_a<Docs>>(&Docs::body), "
                           "join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
}

// A written CROSS JOIN asked for the barrier, which no form that keeps the alias has.
TEST_CASE("codegen: an aliased CROSS JOIN source after a JOIN is joined with its alias and warns") {
    auto result = generateFull("SELECT d.body FROM t JOIN u ON t.n = u.m CROSS JOIN docs d");
    REQUIRE(result.code == "auto rows = storage.select(alias_column<alias_a<Docs>>(&Docs::body), "
                           "join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{CodegenWarning{
                "CROSS JOIN of an aliased source has no sqlite_orm form that writes the alias; generated "
                "join<alias_a<Docs>>(on(true)) answers the same rows, but leaves SQLite free to reorder the join"}});
}

TEST_CASE("codegen: an aliased comma source in a subquery is joined with its alias") {
    REQUIRE(generate("SELECT id FROM t WHERE n IN (SELECT x.m FROM t JOIN docs ON t.n = docs.body, u x)") ==
            "auto rows = storage.select(&T::id, from<T>(), where(in(&T::n, select(alias_column<alias_a<U>>(&U::m), "
            "join<Docs>(on(c(&T::n) == &Docs::body)), join<alias_a<U>>(on(true))))));");
}

// The same for a USING after a comma, which sqlite3 takes as well: `SELECT * FROM t1, t2 USING
// (a)` over rows (1,2),(3,4) and (1,9),(5,6) answers the one row 1|2|9.
TEST_CASE("codegen: comma join USING generates the constraint") {
    auto result = generateFull("SELECT * FROM t1, t2 USING (a)");
    REQUIRE(result.code == "auto rows = storage.get_all<T1>(join<T2>(using_(&T2::a)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 1}, 30)});
}

// A USING names its columns with no node of its own to anchor at, so this one warns unanchored.
TEST_CASE("codegen: CROSS JOIN USING generates the constraint") {
    auto result = generateFull("SELECT * FROM users CROSS JOIN posts USING (user_id)");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(join<Posts>(using_(&Posts::user_id)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                joinStarWarning(SourceLocation{1, 1}, 52),
                CodegenWarning{"CROSS JOIN carrying a constraint has no sqlite_orm form; generated join<Posts>(...) "
                               "answers the same rows, but leaves SQLite free to reorder the join"}});
}

TEST_CASE("codegen: CROSS JOIN USING multiple columns generates the constraint") {
    auto result = generateFull("SELECT * FROM t1 CROSS JOIN t2 USING (a, b)");
    REQUIRE(result.code ==
            "auto rows = storage.get_all<T1>(join<T2>(on(c(&T1::a) == &T2::a and c(&T1::b) == &T2::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                joinStarWarning(SourceLocation{1, 1}, 43),
                CodegenWarning{"CROSS JOIN carrying a constraint has no sqlite_orm form; generated join<T2>(...) "
                               "answers the same rows, but leaves SQLite free to reorder the join"}});
}

// A subquery generates its joins through a loop of its own, which reads the constraint the same way.
TEST_CASE("codegen: CROSS JOIN ON inside a subquery generates the constraint") {
    auto result =
        generateFull("SELECT name FROM users WHERE id IN (SELECT user_id FROM posts CROSS JOIN comments ON posts.id = "
                     "comments.post_id)");
    REQUIRE(result.code == "auto rows = storage.select(&Users::name, from<Users>(), where(in(&Users::id, "
                           "select(&Posts::user_id, join<Comments>(on(c(&Posts::id) == &Comments::post_id))))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"CROSS JOIN carrying a constraint has no sqlite_orm form; generated join<Comments>(...) "
                               "answers the same rows, but leaves SQLite free to reorder the join",
                               SourceLocation{1, 86},
                               27}});
}

// NATURAL CROSS JOIN answers the rows of a NATURAL JOIN, but the CROSS keeps SQLite from
// reordering the tables: measured on sqlite3 3.51.0 with EXPLAIN QUERY PLAN, `FROM big NATURAL
// CROSS JOIN small` scans `big` first, where `NATURAL JOIN` searches the indexed `big` from
// `small`. `natural_join<T>()` has no way to say that, which is what the warning is about.
TEST_CASE("codegen: NATURAL CROSS JOIN generates natural_join and warns") {
    auto result = generateFull("SELECT * FROM users NATURAL CROSS JOIN posts");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(natural_join<Posts>());");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                joinStarWarning(SourceLocation{1, 1}, 44),
                CodegenWarning{"NATURAL CROSS JOIN has no sqlite_orm form; generated natural_join<Posts>() "
                               "answers the same rows, but leaves SQLite free to reorder the join"}});
}

TEST_CASE("codegen: NATURAL JOIN does not warn") {
    auto result = generateFull("SELECT * FROM users NATURAL JOIN posts");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(natural_join<Posts>());");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 1}, 38)});
}

// A subquery generates its joins through a loop of its own, which warns the same way.
TEST_CASE("codegen: NATURAL CROSS JOIN inside a subquery generates natural_join and warns") {
    auto result =
        generateFull("SELECT name FROM users WHERE id IN (SELECT user_id FROM posts NATURAL CROSS JOIN comments)");
    REQUIRE(result.code == "auto rows = storage.select(&Users::name, from<Users>(), where(in(&Users::id, "
                           "select(&Posts::user_id, natural_join<Comments>()))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{CodegenWarning{
                                   "NATURAL CROSS JOIN has no sqlite_orm form; generated natural_join<Comments>() "
                                   "answers the same rows, but leaves SQLite free to reorder the join"}});
}

// A CROSS JOIN with nothing after it is still the form sqlite_orm has: the constraint is what the
// generated join is picked by, not the keyword.
TEST_CASE("codegen: CROSS JOIN without a constraint keeps cross_join") {
    REQUIRE(generateFull("SELECT * FROM users CROSS JOIN posts") ==
            CodeGenResult{"auto rows = storage.get_all<Users>(cross_join<Posts>());",
                          {apiLevelStarSelectDp(1, "Users", "cross_join<Posts>()")},
                          {joinStarWarning(SourceLocation{1, 1}, 36)}});
}

TEST_CASE("codegen: INNER JOIN USING one column") {
    REQUIRE(generate("SELECT * FROM users INNER JOIN posts USING (user_id)") ==
            "auto rows = storage.get_all<Users>(inner_join<Posts>(using_(&Posts::user_id)));");
}

TEST_CASE("codegen: INNER JOIN USING multiple columns") {
    REQUIRE(generate("SELECT * FROM t1 INNER JOIN t2 USING (a, b)") ==
            "auto rows = storage.get_all<T1>(inner_join<T2>(on(c(&T1::a) == &T2::a and c(&T1::b) == &T2::b)));");
}

TEST_CASE("codegen: SELECT column FROM table") {
    auto result = generate("SELECT name FROM users");
    REQUIRE(result == "auto rows = storage.select(&Users::name);");
}

TEST_CASE("codegen: SELECT multiple columns") {
    auto result = generate("SELECT id, name FROM users");
    REQUIRE(result == "auto rows = storage.select(columns(&Users::id, &Users::name));");
}

TEST_CASE("codegen: SELECT with WHERE") {
    auto result = generate("SELECT * FROM users WHERE age > 18");
    REQUIRE(result == "auto rows = storage.get_all<Users>(where(c(&Users::age) > 18));");
}

TEST_CASE("codegen: SELECT column with WHERE") {
    auto result = generate("SELECT name FROM users WHERE id = 1");
    REQUIRE(result == "auto rows = storage.select(&Users::name, where(c(&Users::id) == 1));");
}

TEST_CASE("codegen: SELECT DISTINCT") {
    auto result = generate("SELECT DISTINCT name FROM users");
    REQUIRE(result == "auto rows = storage.select(distinct(&Users::name));");
}

TEST_CASE("codegen: SELECT DISTINCT multiple columns") {
    auto result = generate("SELECT DISTINCT id, name FROM users");
    REQUIRE(result == "auto rows = storage.select(distinct(columns(&Users::id, &Users::name)));");
}

TEST_CASE("codegen: SELECT expression with WHERE") {
    auto result = generate("SELECT id, name FROM users WHERE age >= 18 AND active = 1");
    REQUIRE(result == "auto rows = storage.select(columns(&Users::id, &Users::name), where(c(&Users::age) >= 18 and "
                      "c(&Users::active) == 1));");
}

TEST_CASE("codegen: SELECT with ORDER BY") {
    auto result = generate("SELECT * FROM users ORDER BY name");
    REQUIRE(result == "auto rows = storage.get_all<Users>(order_by(&Users::name));");
}

TEST_CASE("codegen: SELECT with ORDER BY ASC") {
    auto result = generate("SELECT * FROM users ORDER BY name ASC");
    REQUIRE(result == "auto rows = storage.get_all<Users>(order_by(&Users::name).asc());");
}

TEST_CASE("codegen: SELECT with ORDER BY DESC") {
    auto result = generate("SELECT * FROM users ORDER BY age DESC");
    REQUIRE(result == "auto rows = storage.get_all<Users>(order_by(&Users::age).desc());");
}

TEST_CASE("codegen: SELECT with multiple ORDER BY") {
    auto result = generate("SELECT * FROM users ORDER BY name ASC, age DESC");
    REQUIRE(result == "auto rows = storage.get_all<Users>(multi_order_by(order_by(&Users::name).asc(), "
                      "order_by(&Users::age).desc()));");
}

TEST_CASE("codegen: SELECT column with ORDER BY") {
    auto result = generate("SELECT name FROM users ORDER BY name DESC");
    REQUIRE(result == "auto rows = storage.select(&Users::name, order_by(&Users::name).desc());");
}

TEST_CASE("codegen: SELECT with LIMIT") {
    auto result = generate("SELECT * FROM users LIMIT 10");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(10));");
}

TEST_CASE("codegen: SELECT with LIMIT OFFSET") {
    auto result = generate("SELECT * FROM users LIMIT 10 OFFSET 5");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(10, offset(5)));");
}

// `LIMIT -1` is how SQLite spells "no limit"; it used to leave `limit(...)` out of the generated
// code altogether while reporting a parse error on the minus sign.
TEST_CASE("codegen: SELECT with negative LIMIT") {
    auto result = generate("SELECT * FROM users LIMIT -1");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(-1));");
}

TEST_CASE("codegen: SELECT with negative OFFSET") {
    auto result = generate("SELECT * FROM users LIMIT 10 OFFSET -1");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(10, offset(-1)));");
}

TEST_CASE("codegen: SELECT with negative LIMIT and OFFSET") {
    auto result = generate("SELECT * FROM users LIMIT -1 OFFSET 2");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(-1, offset(2)));");
}

TEST_CASE("codegen: SELECT with computed LIMIT") {
    auto result = generate("SELECT * FROM users LIMIT 2 * 3");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(c(2) * 3));");
}

// SQLite's `LIMIT <offset>, <count>` maps to sqlite_orm's explicit offset form.
TEST_CASE("codegen: SELECT with LIMIT offset comma count") {
    auto result = generate("SELECT * FROM users LIMIT 5, 10");
    REQUIRE(result == "auto rows = storage.get_all<Users>(limit(10, offset(5)));");
}

// The clause takes a whole expression now, so the expression generator's diagnostics have to reach
// the statement: generating it outside them left a silent `limit(/* (SELECT ...) */)` behind.
TEST_CASE("codegen: warnings from the LIMIT expression reach the statement") {
    REQUIRE(generateFull("SELECT name FROM users LIMIT 1 COLLATE NOCASE") ==
            CodeGenResult{"auto rows = storage.select(&Users::name, limit(1));",
                          {columnRefStyleDp(1, "&Users::name")},
                          {"COLLATE NOCASE on expressions is not directly supported in sqlite_orm codegen"}});
}

TEST_CASE("codegen: warnings from the OFFSET expression reach the statement") {
    REQUIRE(generateFull("SELECT name FROM users LIMIT 1 OFFSET 2 COLLATE NOCASE") ==
            CodeGenResult{"auto rows = storage.select(&Users::name, limit(1, offset(2)));",
                          {columnRefStyleDp(1, "&Users::name")},
                          {"COLLATE NOCASE on expressions is not directly supported in sqlite_orm codegen"}});
}

// A subquery LIMIT is generated by a second code path with its own diagnostics list.
TEST_CASE("codegen: warnings from a subquery LIMIT expression reach the statement") {
    REQUIRE(generateFull("SELECT (SELECT name FROM users LIMIT 1 COLLATE NOCASE) FROM users") ==
            CodeGenResult{"auto rows = storage.select(select(&Users::name, limit(1)), from<Users>());",
                          {columnRefStyleDp(1, "&Users::name")},
                          {"COLLATE NOCASE on expressions is not directly supported in sqlite_orm codegen"}});
}

// `limit()` with an empty argument list does not compile, and neither does the placeholder that
// stands for the subquery, so the statement is left out whole and the warnings are what say why.
TEST_CASE("codegen: an unmapped subquery in LIMIT is warned about") {
    REQUIRE(generateFull("SELECT name FROM users LIMIT (SELECT a FROM users GROUP BY a)") ==
            CodeGenResult{{},
                          {},
                          {CodegenWarning{"scalar subquery (SELECT ...) is not mapped to sqlite_orm codegen",
                                          SourceLocation{1, 30},
                                          32},
                           "GROUP BY in subquery is not yet mapped to sqlite_orm select(...)",
                           kStatementNotGenerated}});
}

TEST_CASE("codegen: SELECT with GROUP BY") {
    auto result = generate("SELECT name, count(*) FROM users GROUP BY name");
    REQUIRE(result == "auto rows = storage.select(columns(&Users::name, count<Users>()), group_by(&Users::name));");
}

TEST_CASE("codegen: SELECT with GROUP BY HAVING") {
    auto result = generate("SELECT name, count(*) FROM users GROUP BY name HAVING count(*) > 1");
    REQUIRE(result == "auto rows = storage.select(columns(&Users::name, count<Users>()), "
                      "group_by(&Users::name).having(count<Users>() > 1));");
}

// SQLite takes a HAVING with no GROUP BY in front of it and answers the aggregate over the whole
// table only where the condition holds — over a table of one row `SELECT count(*) FROM users
// HAVING count(*) > 1` answers no row on 3.51.0, while the same select without the condition
// answers one. sqlite_orm spells a HAVING condition only as a tail of `group_by(...)`, and there is
// no stand-in for the form: `group_by()` with no term is not SQL, and grouping by a constant is a
// different query (over an empty table `... GROUP BY NULL HAVING count(*) >= 0` answers no row
// where the HAVING form answers one). So the statement is not generated and the warning underlines
// the condition, rather than the select being handed out without it.
TEST_CASE("codegen: SELECT with HAVING and no GROUP BY is not generated") {
    REQUIRE(generateFull("SELECT count(*) FROM users HAVING count(*) > 1") ==
            CodeGenResult{"/* SELECT with HAVING and no GROUP BY */",
                          {},
                          {CodegenWarning{"HAVING without GROUP BY is not mapped to sqlite_orm codegen; sqlite_orm "
                                          "spells a HAVING condition only as group_by(...).having(...)",
                                          SourceLocation{1, 35},
                                          12}}});
}

TEST_CASE("codegen: HAVING and no GROUP BY in a subquery leaves the statement out") {
    REQUIRE(
        generateFull("SELECT * FROM users WHERE id IN (SELECT count(*) FROM users HAVING count(*) > 1)") ==
        CodeGenResult{{},
                      {},
                      {"HAVING without GROUP BY in subquery is not mapped to sqlite_orm select(...)",
                       CodegenWarning{"IN (SELECT ...) is not mapped to sqlite_orm codegen", SourceLocation{1, 27}, 54},
                       kStatementNotGenerated}});
}

TEST_CASE("codegen: SELECT with WHERE + ORDER BY + LIMIT") {
    auto result = generate("SELECT * FROM users WHERE age > 18 ORDER BY name LIMIT 10");
    REQUIRE(result ==
            "auto rows = storage.get_all<Users>(where(c(&Users::age) > 18), order_by(&Users::name), limit(10));");
}

TEST_CASE("codegen: EXISTS (SELECT *)") {
    REQUIRE(generate("EXISTS (SELECT * FROM users)") == "exists(select(asterisk<Users>()))");
}

TEST_CASE("codegen: scalar subquery with COUNT(*)") {
    REQUIRE(generate("(SELECT COUNT(*) FROM t)") == "select(count<T>())");
}

TEST_CASE("codegen: IN with subquery") {
    REQUIRE(generate("id IN (SELECT id FROM users)") == "in(&User::id, select(&Users::id))");
}

TEST_CASE("codegen: comparison to scalar MAX subquery") {
    auto result = generateFull("id > (SELECT MAX(x) FROM t)");
    REQUIRE(result.code == "c(&User::id) > select(max(&T::x))");
}

// A scalar subquery generates a `select_t`, which no sqlite_orm operator takes on its own: as the
// left operand it came out bare — `select(count<T>()) > 0` — and found no `operator>`. The wrapping
// variants now quote it on their side the way they quote a literal.
TEST_CASE("codegen: scalar subquery as the left operand of a binary operator") {
    SECTION("comparisons") {
        REQUIRE(generate("(SELECT COUNT(*) FROM t) > 0") == "c(select(count<T>())) > 0");
        REQUIRE(generate("(SELECT COUNT(*) FROM t) = 1") == "c(select(count<T>())) == 1");
        REQUIRE(generate("(SELECT COUNT(*) FROM t) < 9") == "c(select(count<T>())) < 9");
        REQUIRE(generate("(SELECT COUNT(*) FROM t) != 9") == "c(select(count<T>())) != 9");
        REQUIRE(generate("(SELECT x FROM t LIMIT 1) > 0") == "c(select(&T::x, limit(1))) > 0");
    }
    SECTION("arithmetic and concatenation") {
        REQUIRE(generate("(SELECT COUNT(*) FROM t) + 1") == "c(select(count<T>())) + 1");
        REQUIRE(generate("(SELECT COUNT(*) FROM t) * 2") == "c(select(count<T>())) * 2");
        REQUIRE(generate("(SELECT COUNT(*) FROM t) || 'x'") == R"(c(select(count<T>())) || "x")");
    }
    SECTION("beside a column, another subquery and a nested operator") {
        REQUIRE(generate("(SELECT MAX(x) FROM t) > id") == "c(select(max(&T::x))) > &User::id");
        REQUIRE(generate("(SELECT MAX(x) FROM t) > (SELECT MIN(x) FROM t)") ==
                "c(select(max(&T::x))) > select(min(&T::x))");
        REQUIRE(generate("(SELECT COUNT(*) FROM t) + 1 > 2") == "c(select(count<T>())) + 1 > 2");
    }
    SECTION("the wrapping variants quote the subquery on their own side") {
        CodeGenPolicy policy;
        policy.chosenAlternativeValueByCategory["expr_style"] = "operator_wrap_right";
        REQUIRE(
            generateWithPolicy("SELECT 1 FROM t WHERE (SELECT MAX(x) FROM t) > (SELECT MIN(x) FROM t);", policy).code ==
            "auto rows = storage.select(1, from<T>(), where(select(max(&T::x)) > "
            "c(select(min(&T::x)))));");
        policy.chosenAlternativeValueByCategory["expr_style"] = "operator_wrap_both";
        REQUIRE(generateWithPolicy("SELECT 1 FROM t WHERE (SELECT MAX(x) FROM t) > 0;", policy).code ==
                "auto rows = storage.select(1, from<T>(), where(c(select(max(&T::x))) > c(0)));");
    }
}

TEST_CASE("codegen: UNION two literal SELECTs") {
    REQUIRE(generate("SELECT 1 UNION SELECT 2") == "auto rows = storage.select(union_(select(1), select(2)));");
}

TEST_CASE("codegen: UNION ALL") {
    REQUIRE(generate("SELECT 1 UNION ALL SELECT 2") == "auto rows = storage.select(union_all(select(1), select(2)));");
}

TEST_CASE("codegen: INTERSECT") {
    REQUIRE(generate("SELECT 1 INTERSECT SELECT 2") == "auto rows = storage.select(intersect(select(1), select(2)));");
}

TEST_CASE("codegen: EXCEPT") {
    REQUIRE(generate("SELECT 1 EXCEPT SELECT 2") == "auto rows = storage.select(except(select(1), select(2)));");
}

// sqlite_orm has no nested compound: each arm of `union_(...)` must be a `select_t`, so
// `union_(union_(a, b), c)` does not compile. A chain of one operator is one variadic call.
TEST_CASE("codegen: a compound of three or more arms of one operator is one variadic call") {
    REQUIRE(generate("SELECT 1 UNION SELECT 2 UNION SELECT 3") ==
            "auto rows = storage.select(union_(select(1), select(2), select(3)));");
    REQUIRE(generate("SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT 3 UNION ALL SELECT 4") ==
            "auto rows = storage.select(union_all(select(1), select(2), select(3), select(4)));");
    REQUIRE(generate("SELECT 1 INTERSECT SELECT 2 INTERSECT SELECT 3") ==
            "auto rows = storage.select(intersect(select(1), select(2), select(3)));");
    REQUIRE(generate("SELECT 1 EXCEPT SELECT 2 EXCEPT SELECT 3") ==
            "auto rows = storage.select(except(select(1), select(2), select(3)));");
}

// SQLite groups a mixed chain from the left, `(a UNION b) UNION ALL c`, and only a nested call
// would say that — which sqlite_orm does not compile. So the statement is not generated.
TEST_CASE("codegen: a compound that mixes operators is not generated") {
    REQUIRE(generateFull("SELECT 1 UNION SELECT 2 UNION ALL SELECT 3") ==
            CodeGenResult{"/* compound SELECT */",
                          {},
                          {CodegenWarning{"compound SELECT (UNION / INTERSECT / EXCEPT) is not mapped to sqlite_orm "
                                          "codegen",
                                          SourceLocation{1, 1},
                                          42},
                           CodegenWarning{"compound SELECT that mixes UNION / UNION ALL / INTERSECT / EXCEPT is not "
                                          "mapped to sqlite_orm codegen: sqlite_orm takes one operator per call and "
                                          "does not nest a compound as an arm of another",
                                          SourceLocation{1, 35},
                                          8}}});
    // The underline goes to the arm the first differing operator joins, however late it comes.
    REQUIRE(generateFull("SELECT 1 UNION SELECT 2 UNION SELECT 3 INTERSECT SELECT 2") ==
            CodeGenResult{"/* compound SELECT */",
                          {},
                          {CodegenWarning{"compound SELECT (UNION / INTERSECT / EXCEPT) is not mapped to sqlite_orm "
                                          "codegen",
                                          SourceLocation{1, 1},
                                          57},
                           CodegenWarning{"compound SELECT that mixes UNION / UNION ALL / INTERSECT / EXCEPT is not "
                                          "mapped to sqlite_orm codegen: sqlite_orm takes one operator per call and "
                                          "does not nest a compound as an arm of another",
                                          SourceLocation{1, 50},
                                          8}}});
}

TEST_CASE("codegen: derived FROM emits stub and warning") {
    REQUIRE(
        generateFull("SELECT n FROM (SELECT 1 AS n) t") ==
        CodeGenResult{
            "/* SELECT with derived FROM */",
            {},
            {CodegenWarning{"subselect in FROM is not supported in sqlite_orm codegen", SourceLocation{1, 16}, 13}}});
}

TEST_CASE("codegen: ORDER BY COLLATE") {
    REQUIRE(generate("SELECT * FROM users ORDER BY name COLLATE NOCASE;") ==
            "auto rows = storage.get_all<Users>(order_by(&Users::name).collate_nocase());");
}

TEST_CASE("codegen: VALUES standalone") {
    REQUIRE(generate("VALUES (1, 'a'), (2, 'b');") == "auto rows = storage.select(columns(1, \"a\"));");
}

TEST_CASE("codegen: SELECT single column with alias") {
    auto result = generateFull("SELECT name AS user_name FROM users");
    REQUIRE(result.code == "struct User_nameAlias : sqlite_orm::alias_tag {\n"
                           "    static const std::string& get() {\n"
                           "        static const std::string res = \"user_name\";\n"
                           "        return res;\n"
                           "    }\n"
                           "};\n"
                           "auto rows = storage.select(as<User_nameAlias>(&Users::name));");
    REQUIRE(!result.warnings.empty());
}

TEST_CASE("codegen: SELECT multiple columns with one alias") {
    auto result = generate("SELECT id, name AS user_name FROM users");
    REQUIRE(result == "struct User_nameAlias : sqlite_orm::alias_tag {\n"
                      "    static const std::string& get() {\n"
                      "        static const std::string res = \"user_name\";\n"
                      "        return res;\n"
                      "    }\n"
                      "};\n"
                      "auto rows = storage.select(columns(&Users::id, as<User_nameAlias>(&Users::name)));");
}

TEST_CASE("codegen: SELECT column with string literal alias") {
    auto result = generate("SELECT name AS 'UserName' FROM users");
    REQUIRE(result == "struct UserNameAlias : sqlite_orm::alias_tag {\n"
                      "    static const std::string& get() {\n"
                      "        static const std::string res = \"UserName\";\n"
                      "        return res;\n"
                      "    }\n"
                      "};\n"
                      "auto rows = storage.select(as<UserNameAlias>(&Users::name));");
}

TEST_CASE("codegen: SELECT DISTINCT column with alias") {
    auto result = generate("SELECT DISTINCT name AS user_name FROM users");
    REQUIRE(result == "struct User_nameAlias : sqlite_orm::alias_tag {\n"
                      "    static const std::string& get() {\n"
                      "        static const std::string res = \"user_name\";\n"
                      "        return res;\n"
                      "    }\n"
                      "};\n"
                      "auto rows = storage.select(distinct(as<User_nameAlias>(&Users::name)));");
}

TEST_CASE("codegen: SELECT DISTINCT multiple columns with aliases") {
    auto result = generate("SELECT DISTINCT id AS ID, name AS user_name FROM users");
    REQUIRE(
        result ==
        "struct IDAlias : sqlite_orm::alias_tag {\n"
        "    static const std::string& get() {\n"
        "        static const std::string res = \"ID\";\n"
        "        return res;\n"
        "    }\n"
        "};\n"
        "struct User_nameAlias : sqlite_orm::alias_tag {\n"
        "    static const std::string& get() {\n"
        "        static const std::string res = \"user_name\";\n"
        "        return res;\n"
        "    }\n"
        "};\n"
        "auto rows = storage.select(distinct(columns(as<IDAlias>(&Users::id), as<User_nameAlias>(&Users::name))));");
}

TEST_CASE("codegen: SELECT without alias is unchanged") {
    auto result = generate("SELECT id, name FROM users");
    REQUIRE(result == "auto rows = storage.select(columns(&Users::id, &Users::name));");
}

TEST_CASE("codegen: SELECT implicit column alias (without AS)") {
    auto result = generateFull("SELECT name user_name FROM users");
    REQUIRE(result.code == "struct User_nameAlias : sqlite_orm::alias_tag {\n"
                           "    static const std::string& get() {\n"
                           "        static const std::string res = \"user_name\";\n"
                           "        return res;\n"
                           "    }\n"
                           "};\n"
                           "auto rows = storage.select(as<User_nameAlias>(&Users::name));");
}

TEST_CASE("codegen: SELECT builtin colalias for single-letter alias") {
    auto result = generateFull("SELECT name AS i FROM users");
    REQUIRE(result.code == "auto rows = storage.select(as<colalias_i>(&Users::name));");
    bool hasBuiltinWarning = false;
    for (const auto& w: result.warnings) {
        if (w.message.find("colalias_") != std::string::npos)
            hasBuiltinWarning = true;
    }
    REQUIRE(hasBuiltinWarning);
}

TEST_CASE("codegen: SELECT alias referenced in WHERE and ORDER BY") {
    auto result = generate("SELECT name, instr(abilities, 'o') i "
                           "FROM marvel "
                           "WHERE i > 0 "
                           "ORDER BY i");
    REQUIRE(result == "auto rows = storage.select("
                      "columns(&Marvel::name, as<colalias_i>(as_optional(instr(&Marvel::abilities, \"o\")))), "
                      "where(c(get<colalias_i>()) > 0), "
                      "order_by(get<colalias_i>()));");
}

TEST_CASE("codegen: SELECT alias referenced in ORDER BY with custom struct") {
    auto result = generate("SELECT name AS user_name FROM users ORDER BY user_name");
    REQUIRE(result == "struct User_nameAlias : sqlite_orm::alias_tag {\n"
                      "    static const std::string& get() {\n"
                      "        static const std::string res = \"user_name\";\n"
                      "        return res;\n"
                      "    }\n"
                      "};\n"
                      "auto rows = storage.select(as<User_nameAlias>(&Users::name), "
                      "order_by(get<User_nameAlias>()));");
}

TEST_CASE("codegen: column_alias_style decision point offers C++20 alternative") {
    const std::string chosenCode = "auto rows = storage.select(as<colalias_i>(&Users::name));";
    const std::string cpp20AltCode = "constexpr orm_column_alias auto i = \"i\"_col;\n"
                                     "auto rows = storage.select(as<i>(&Users::name));";
    REQUIRE(
        generateFull("SELECT name AS i FROM users") ==
        CodeGenResult{
            chosenCode,
            {columnRefStyleDp(1, "&Users::name"),
             DecisionPoint{
                 2,
                 "column_alias_style",
                 "alias_tag",
                 chosenCode,
                 {Option{"alias_tag",
                         chosenCode,
                         "alias_tag / colalias_* / generated struct (default; wider compiler "
                         "support)"},
                  Option{"cpp20_literal",
                         cpp20AltCode,
                         "C++20 literal aliases (`orm_column_alias`, `_col`)",
                         false,
                         {CodegenComment{std::string(kExpectedCpp20ColumnAliasComment), SourceLocation{1, 16}, 1}},
                         20}}}},
            {"SELECT column alias uses sqlite_orm built-in colalias_* types; requires `using namespace sqlite_orm`"},
            {},
            {}});
}

TEST_CASE("codegen: column_alias_style cpp20_literal policy") {
    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["column_alias_style"] = "cpp20_literal";
    const char* sql = "SELECT name, instr(abilities, 'o') i "
                      "FROM marvel "
                      "WHERE i > 0 "
                      "ORDER BY i";

    const std::string mainCode =
        "constexpr orm_column_alias auto i = \"i\"_col;\n"
        "auto rows = storage.select(columns(&Marvel::name, as<i>(as_optional(instr(&Marvel::abilities, \"o\")))), "
        "where(i > 0), order_by(i));";
    const std::string aliasTagAltCode = "auto rows = storage.select(columns(&Marvel::name, "
                                        "as<colalias_i>(as_optional(instr(&Marvel::abilities, \"o\")))), "
                                        "where(c(get<colalias_i>()) > 0), order_by(get<colalias_i>()));";

    REQUIRE(generateWithPolicy(sql, policy) ==
            CodeGenResult{mainCode,
                          {columnRefStyleDp(1, "&Marvel::name"),
                           columnRefStyleDp(2, "&Marvel::abilities"),
                           DecisionPoint{3,
                                         "expr_style",
                                         "operator_wrap_left",
                                         "i > 0",
                                         {Option{"operator_wrap_left", "i > 0", "wrap left operand"},
                                          Option{"operator_wrap_right", "i > c(0)", "wrap right operand"},
                                          Option{"functional", "greater_than(i, 0)", "functional style"},
                                          Option{"operator_wrap_both", "i > c(0)", "wrap both operands", true}}},
                           DecisionPoint{4,
                                         "column_alias_style",
                                         "cpp20_literal",
                                         mainCode,
                                         {Option{"alias_tag",
                                                 aliasTagAltCode,
                                                 "alias_tag / colalias_* / generated struct (default; wider compiler "
                                                 "support)"},
                                          Option{"cpp20_literal",
                                                 mainCode,
                                                 "C++20 literal aliases (`orm_column_alias`, `_col`)",
                                                 false,
                                                 {},
                                                 20}}}},
                          {},
                          {},
                          {CodegenComment{std::string(kExpectedCpp20ColumnAliasComment), SourceLocation{1, 36}, 1}}});
}

TEST_CASE("codegen: SELECT with window function OVER(), bind params in WHERE and LIMIT") {
    auto result = generate("SELECT id, firstName, lastName, count(id) OVER() FROM user_profile WHERE id > :refId ORDER "
                           "BY id LIMIT :resultperpage;");
    REQUIRE(result == "auto rows = storage.select(columns(&UserProfile::id, &UserProfile::firstName, "
                      "&UserProfile::lastName, count(&UserProfile::id).over()), where(c(&UserProfile::id) > refId), "
                      "order_by(&UserProfile::id), limit(resultperpage));");
}

TEST_CASE("codegen: MATCH against a column") {
    auto result = generate("SELECT * FROM docs WHERE body MATCH 'sqlite'");
    REQUIRE(result == "auto rows = storage.get_all<Docs>(where(match(&Docs::body, \"sqlite\")));");
}

// The function spelling names its field under the same `match_t`, where sqlite_orm's
// `ast_iterator` does not look, so the FROM is written out as for the operator (card 488).
TEST_CASE("codegen: function-spelled MATCH against a column writes out its FROM") {
    auto result = generate("SELECT 1 FROM docs WHERE match('hello', body)");
    REQUIRE(result == "auto rows = storage.select(1, from<Docs>(), where(match(&Docs::body, \"hello\")));");
    REQUIRE(generate("SELECT iif(match('x', a), 1, 2) FROM users;") ==
            "auto rows = storage.select(iif(match(&Users::a, \"x\"), 1, 2), from<Users>());");
    REQUIRE(generate("SELECT iif(match('x', u.a), 1, 2) FROM users u;") ==
            "auto rows = storage.select(iif(match(alias_column<alias_a<Users>>(&Users::a), \"x\"), 1, 2), "
            "from<alias_a<Users>>());");
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT iif(match('x', uid), 1, 2) FROM orders);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(iif(match(&Orders::uid, "
            "\"x\"), 1, 2), from<Orders>()))));");
}

// SQLite calls `X MATCH Y` as `match(Y, X)`, so the function spelling's second argument is the
// field and its first the pattern; written the other way round, the call is generated the other
// way round too, the pattern standing where sqlite_orm's `match()` takes the field (card 602).
TEST_CASE("codegen: function-spelled MATCH takes its field from the second argument") {
    REQUIRE(generate("SELECT 1 FROM docs WHERE match('hello', body)") ==
            "auto rows = storage.select(1, from<Docs>(), where(match(&Docs::body, \"hello\")));");
    REQUIRE(generate("SELECT 1 FROM docs WHERE match(body, 'hello')") ==
            "auto rows = storage.select(1, where(match(\"hello\", &Docs::body)));");
}

TEST_CASE("codegen: MATCH against the FTS5 table name uses the hidden any column") {
    auto result = generateFull("SELECT * FROM docs_search WHERE docs_search MATCH 'sqlite'");
    REQUIRE(result.code == "auto rows = storage.get_all<DocsSearch>(where(match(c<DocsSearch>()->*&fts5::hidden::any, "
                           "\"sqlite\")));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"MATCH against table \"docs_search\" maps to the hidden FTS5 'any' "
                                        "column; requires an FTS5 virtual table mapped as DocsSearch"});
}

// The hidden column is named after the table, and an aliased source answers to its alias alone:
// `docs_search` here is the column `"b"."docs_search"`, while a `"docs_search"."docs_search"`
// names a source the FROM does not have and SQLite refuses the statement (card 1869569574559549019).
TEST_CASE("codegen: MATCH against an aliased FTS5 table name") {
    auto result =
        generateFull("SELECT d.* FROM docs d JOIN docs_search s ON d.id = s.rowid WHERE docs_search MATCH 'word'");
    REQUIRE(result.code ==
            "auto rows = storage.select(asterisk<alias_a<Docs>>(), join<alias_b<DocsSearch>>(on("
            "alias_column<alias_a<Docs>>(&Docs::id) == alias_column<alias_b<DocsSearch>>(&DocsSearch::rowid))), "
            "where(match(alias_column<alias_b<DocsSearch>>(c<DocsSearch>()->*&fts5::hidden::any), "
            "\"word\")));");
}

TEST_CASE("codegen: MATCH against the table name of an aliased FTS5 source names the alias") {
    auto result = generateFull("SELECT 1 FROM docs d WHERE docs MATCH 'hello'");
    REQUIRE(result.code == "auto rows = storage.select(1, from<alias_a<Docs>>(), "
                           "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"MATCH against table \"docs\" maps to the hidden FTS5 'any' column; "
                                        "requires an FTS5 virtual table mapped as Docs"});
}

TEST_CASE("codegen: MATCH against the table name of an aliased FTS5 source C++20 style") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT 1 FROM docs d WHERE docs MATCH 'hello'", pol);
    REQUIRE(result.code == "constexpr orm_table_alias auto d = \"d\"_alias.for_<Docs>();\n"
                           "auto rows = storage.select(1, from<d>(), "
                           "where(match(d->*(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
}

// A bare `*` reads the row as the plain struct, and `get_all<Docs>()` writes `FROM "docs"` with no
// alias, so the hidden column names the plain table as well: an `alias_column<alias_a<Docs>>` here
// serializes as `"a"."docs"`, names a source the FROM does not have and throws `SQL logic error`.
TEST_CASE("codegen: MATCH against the table name of an aliased FTS5 source under a bare star") {
    auto result = generateFull("SELECT * FROM docs d WHERE docs MATCH 'hello'");
    REQUIRE(result.code ==
            "auto rows = storage.get_all<Docs>(where(match(c<Docs>()->*&fts5::hidden::any, \"hello\")));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"MATCH against table \"docs\" maps to the hidden FTS5 'any' column; "
                                        "requires an FTS5 virtual table mapped as Docs"});
}

// A bare `*` writes no alias for its leading source: `get_all<T>()` writes `FROM "t"`. A join
// writes its alias out — `join<alias_a<Docs>>(on(…))`, `left_join<…>(on(…))` and the
// `join<alias_a<Docs>>(on(true))` a comma source is written as — so the hidden column of such a
// source names the alias.
TEST_CASE("codegen: MATCH against the table name of a joined aliased FTS5 source under a bare star") {
    REQUIRE(generateFull("SELECT * FROM t JOIN docs d ON t.n = d.body WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.get_all<T>(join<alias_a<Docs>>(on(c(&T::n) == "
            "alias_column<alias_a<Docs>>(&Docs::body))), "
            "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
    REQUIRE(generateFull("SELECT * FROM t LEFT JOIN docs d ON t.n = d.body WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.get_all<T>(left_join<alias_a<Docs>>(on(c(&T::n) == "
            "alias_column<alias_a<Docs>>(&Docs::body))), "
            "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
    REQUIRE(generateFull("SELECT * FROM t, docs d WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.get_all<T>(join<alias_a<Docs>>(on(true)), "
            "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
}

// `natural_join<alias_b<T>>()` writes no alias wherever it stands, so its source keeps the plain
// hidden column. A comma after a constrained join is written as `join<alias_b<T>>(on(true))`,
// which writes the alias, so the hidden column names it with a `*` and without one (card 490).
TEST_CASE("codegen: MATCH against the table name of an aliased FTS5 source written without its alias") {
    REQUIRE(generateFull("SELECT * FROM t JOIN u ON t.n = u.m, docs d WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.get_all<T>(join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)), "
            "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
    REQUIRE(generateFull("SELECT t.id FROM t JOIN u ON t.n = u.m, docs d WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.select(&T::id, join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)), "
            "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
    REQUIRE(generateFull("SELECT t.id FROM t JOIN u x ON t.n = x.m, docs d WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.select(&T::id, join<alias_a<U>>(on(c(&T::n) == alias_column<alias_a<U>>(&U::m))), "
            "join<alias_b<Docs>>(on(true)), "
            "where(match(alias_column<alias_b<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));");
    REQUIRE(generateFull("SELECT t.id FROM t NATURAL JOIN docs d WHERE docs MATCH 'hello'").code ==
            "auto rows = storage.select(&T::id, natural_join<alias_a<Docs>>(), "
            "where(match(c<Docs>()->*&fts5::hidden::any, \"hello\")));");
}

// The same holds for a column the select qualifies with that alias: it names the plain table, as
// `natural_join<alias_b<T>>()` leaves it, beside a star and beside a select list alike. It was
// `alias_column<alias_a<Posts>>` before card 476, an alias the statement never writes.
TEST_CASE("codegen: a column qualified with the alias of a natural join names the plain table") {
    REQUIRE(generateFull("SELECT * FROM users NATURAL JOIN posts b WHERE b.title = 'x'").code ==
            "auto rows = storage.get_all<Users>(natural_join<alias_a<Posts>>(), where(c(&Posts::title) == \"x\"));");
    REQUIRE(generateFull("SELECT u.name FROM users u NATURAL JOIN posts b WHERE b.title = 'x'").code ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), natural_join<alias_b<Posts>>(), "
            "where(c(&Posts::title) == \"x\"));");
}

// The alias is no column of the source: SQLite answers `no such column: d`, so the name is not
// taken for the hidden column and goes out as any other column the table does not declare.
TEST_CASE("codegen: MATCH against the alias of an FTS5 source is not the hidden column") {
    auto result = generateFull("SELECT 1 FROM docs d WHERE d MATCH 'hello'");
    REQUIRE(result.code == "auto rows = storage.select(1, from<alias_a<Docs>>(), "
                           "where(match(alias_column<alias_a<Docs>>(&Docs::d), \"hello\")));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
}

namespace {
    const sqlite2orm::DecisionPoint* findDecisionPoint(const sqlite2orm::CodeGenResult& result,
                                                       std::string_view category) {
        for (const auto& dp: result.decisionPoints) {
            if (dp.category == category) {
                return &dp;
            }
        }
        return nullptr;
    }

    bool hasOptionValue(const sqlite2orm::DecisionPoint& dp, std::string_view value) {
        for (const auto& option: dp.options) {
            if (option.value == value) {
                return true;
            }
        }
        return false;
    }
}  // namespace

TEST_CASE("codegen: targetCppStandard 17 drops the C++20 column_alias option") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 17;
    auto result = generateWithPolicy("SELECT name AS i FROM users", policy);
    const auto* dp = findDecisionPoint(result, "column_alias_style");
    REQUIRE(dp != nullptr);
    CHECK(dp->chosenValue == "alias_tag");
    CHECK(hasOptionValue(*dp, "alias_tag"));
    CHECK_FALSE(hasOptionValue(*dp, "cpp20_literal"));
    for (const auto& option: dp->options) {
        CHECK(option.minCppStandard <= 17);
    }
}

TEST_CASE("codegen: default targetCppStandard 20 keeps the C++20 column_alias option") {
    auto result = generateFull("SELECT name AS i FROM users");
    const auto* dp = findDecisionPoint(result, "column_alias_style");
    REQUIRE(dp != nullptr);
    CHECK(hasOptionValue(*dp, "cpp20_literal"));
}

TEST_CASE("codegen: targetCppStandard 17 drops the C++20 table_alias option") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 17;
    auto result = generateWithPolicy("SELECT u.id FROM users u", policy);
    const auto* dp = findDecisionPoint(result, "table_alias_style");
    REQUIRE(dp != nullptr);
    CHECK(dp->chosenValue == "pre_cpp20");
    CHECK_FALSE(hasOptionValue(*dp, "cpp20"));
}

TEST_CASE("codegen: explicit C++20 table_alias policy is overridden by targetCppStandard 17") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 17;
    policy.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT u.id FROM users u", policy);
    const auto* dp = findDecisionPoint(result, "table_alias_style");
    REQUIRE(dp != nullptr);
    CHECK(dp->chosenValue == "pre_cpp20");
    CHECK_FALSE(hasOptionValue(*dp, "cpp20"));
}

// sqlite_orm types a binary operator from the operator alone — `double` for the arithmetic ones,
// `bool` for a comparison, `std::string` for `||` — and none of those can hold a NULL, so a NULL
// row used to reach the caller as 0 / false / "". `as_optional` leaves the SQL untouched and hands
// back a `std::optional` instead. A unary operator is typed the same way, whether it keeps its
// shape (`~x`) or becomes the subtraction `(c(0) - x)` a negation is generated as. Values checked
// against sqlite3 3.51 in "runtime: a result column that can be NULL reads the NULL back". The CAST
// inside the `~a` column is the int64 widening of
// "codegen: a bitwise result column is cast to an int64_t", which the widening rule here is
// independent of.
TEST_CASE("codegen: a result column that can be NULL is generated as as_optional") {
    REQUIRE(generate("SELECT a + 1 FROM users;") == "auto rows = storage.select(as_optional(c(&Users::a) + 1));");
    REQUIRE(generate("SELECT a * 2 FROM users;") == "auto rows = storage.select(as_optional(c(&Users::a) * 2));");
    REQUIRE(generate("SELECT 0 - a FROM users;") == "auto rows = storage.select(as_optional(c(0) - &Users::a));");
    REQUIRE(generate("SELECT -a FROM users;") == "auto rows = storage.select(as_optional((c(0) - c(&Users::a))));");
    REQUIRE(generate("SELECT ~a FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(~c(&Users::a))));");
    REQUIRE(generate("SELECT a > 0 FROM users;") == "auto rows = storage.select(as_optional(c(&Users::a) > 0));");
    REQUIRE(generate("SELECT a AND 1 FROM users;") == "auto rows = storage.select(as_optional(c(&Users::a) and 1));");
    REQUIRE(generate("SELECT a || 'x' FROM users;") ==
            "auto rows = storage.select(as_optional(c(&Users::a) || \"x\"));");
    REQUIRE(generate("SELECT NULL + 1;") == "auto rows = storage.select(as_optional(c(nullptr) + 1));");
    // SQLite answers a division by zero with NULL rather than an error, so even an expression whose
    // operands are both spelled out in the SQL can come back NULL.
    REQUIRE(generate("SELECT 1 / 0;") == "auto rows = storage.select(as_optional(c(1) / 0));");
    REQUIRE(generate("SELECT 1 % 0;") == "auto rows = storage.select(as_optional(c(1) % 0));");
}

// A COLLATE has no sqlite_orm form, so the result column comes out as the node under it comes out —
// and it is that node the widening is decided from. Looking at the COLLATE instead left the column
// unwidened, and a NULL row reached the caller as 0 where sqlite3 3.51 answers NULL. A NULL test or
// a plain column under the COLLATE is not widened, for the same reason it is not widened bare.
// Values checked in "runtime: a result column under a dropped COLLATE reads the NULL back".
TEST_CASE("codegen: a result column under a dropped COLLATE is widened like the node under it") {
    REQUIRE(generate("SELECT (a + 1) COLLATE BINARY FROM users;") ==
            "auto rows = storage.select(as_optional(c(&Users::a) + 1));");
    REQUIRE(generate("SELECT (a || 'x') COLLATE NOCASE FROM users;") ==
            "auto rows = storage.select(as_optional(c(&Users::a) || \"x\"));");
    REQUIRE(generate("SELECT (-a) COLLATE BINARY FROM users;") ==
            "auto rows = storage.select(as_optional((c(0) - c(&Users::a))));");
    REQUIRE(generate("SELECT (a IS NULL) COLLATE BINARY FROM users;") ==
            "auto rows = storage.select(is_null(&Users::a));");
    REQUIRE(generate("SELECT a COLLATE BINARY FROM users;") == "auto rows = storage.select(&Users::a);");
}

// Only what sqlite_orm cannot type nullably on its own is widened: a column carries its field's
// type, `abs(...)` is a `std::unique_ptr`, NULL itself is a `std::nullptr_t`, `IS NULL` is the test
// for a NULL and never is one, and an operator over literals alone has no NULL to report.
TEST_CASE("codegen: a result column that cannot be NULL keeps the type sqlite_orm gives it") {
    REQUIRE(generate("SELECT 1 + 2;") == "auto rows = storage.select(c(1) + 2);");
    REQUIRE(generate("SELECT 'a' || 'b';") == "auto rows = storage.select(c(\"a\") || \"b\");");
    REQUIRE(generate("SELECT a FROM users;") == "auto rows = storage.select(&Users::a);");
    REQUIRE(generate("SELECT NULL;") == "auto rows = storage.select(nullptr);");
    REQUIRE(generate("SELECT abs(a) FROM users;") == "auto rows = storage.select(sqlite_orm::abs(&Users::a));");
    REQUIRE(generate("SELECT a IS NULL FROM users;") == "auto rows = storage.select(is_null(&Users::a));");
}

// A scalar subquery is read back through the result column of the nested `select(...)`: sqlite_orm
// types a `select_t` as the column list it carries, so `(SELECT 1 / 0)` reached the caller as the 0
// of the `double` the division is typed as, where sqlite3 3.51 answers NULL. The widening wraps the
// subquery rather than the column inside it — `as_optional` serializes its operand and nothing
// else, so the SQL stays the same byte for byte, and the nested `select(...)` is generated by the
// path a view body, a CTE, an IN and an INSERT ... SELECT share, none of which hands a result
// column to a caller. Values checked in "runtime: a scalar subquery result column reads the NULL
// back".
TEST_CASE("codegen: a scalar subquery whose result column can be NULL is generated as as_optional") {
    REQUIRE(generate("SELECT (SELECT 1 / 0);") == "auto rows = storage.select(as_optional(select(c(1) / 0)));");
    REQUIRE(generate("SELECT (SELECT 0 * (1e300 * 1e300));") ==
            "auto rows = storage.select(as_optional(select(c(0) * (c(1e300) * 1e300))));");
    REQUIRE(generate("SELECT (SELECT a + 1 FROM users) FROM users;") ==
            "auto rows = storage.select(as_optional(select(c(&Users::a) + 1)), from<Users>());");
    REQUIRE(generate("SELECT (SELECT a > 0 FROM users) FROM users;") ==
            "auto rows = storage.select(as_optional(select(c(&Users::a) > 0)), from<Users>());");
    // The question is asked of the nested result column however deep the nesting runs, and one
    // `as_optional` at the outermost subquery is what the caller reads the value through.
    REQUIRE(generate("SELECT (SELECT (SELECT 1 / 0));") ==
            "auto rows = storage.select(as_optional(select(select(c(1) / 0))));");
    REQUIRE(generate("SELECT DISTINCT (SELECT 1 / 0);") ==
            "auto rows = storage.select(distinct(as_optional(select(c(1) / 0))));");
    REQUIRE(generate("SELECT (SELECT 1 / 0), 5;") ==
            "auto rows = storage.select(columns(as_optional(select(c(1) / 0)), 5));");
}

// The widening is the one asked of the nested result column, so a subquery over a column sqlite_orm
// already types nullably is left plain, and so is one whose column holds no NULL. A subquery in a
// WHERE is no result column at all: nothing reads its value back.
TEST_CASE("codegen: a scalar subquery that needs no widening keeps the type sqlite_orm gives it") {
    REQUIRE(generate("SELECT (SELECT 1);") == "auto rows = storage.select(select(1));");
    REQUIRE(generate("SELECT (SELECT max(a) FROM users) FROM users;") ==
            "auto rows = storage.select(select(max(&Users::a)), from<Users>());");
    REQUIRE(generate("SELECT (SELECT abs(a) FROM users) FROM users;") ==
            "auto rows = storage.select(select(sqlite_orm::abs(&Users::a)), from<Users>());");
    // `(SELECT a FROM users)` is NULL on an empty table however the column is declared, but a column
    // no schema resolves may be a field that holds an optional already, so it is left alone. The
    // schema answers in "codegen: a scalar subquery that may answer no row is generated as
    // as_optional".
    REQUIRE(generate("SELECT (SELECT a FROM users) FROM users;") ==
            "auto rows = storage.select(select(&Users::a), from<Users>());");
    REQUIRE(generate("SELECT a FROM users WHERE (SELECT 1 / 0);") ==
            "auto rows = storage.select(&Users::a, where(select(c(1) / 0)));");
    // A subquery of more than one column carries no single result column to widen: sqlite3 3.51
    // rejects it ("sub-select returns 2 columns - expected 1"), and `as_optional` over the
    // `columns(...)` tuple would not compile.
    REQUIRE(generate("SELECT (SELECT 1 / 0, 2);") == "auto rows = storage.select(select(columns(c(1) / 0, 2)));");
}

// SQLite reads a scalar subquery that answers no row as NULL whatever its result column is:
// sqlite3 3.51 answers `typeof((SELECT a FROM t))`, `typeof((SELECT 1 WHERE 0))` and
// `typeof((SELECT 1 LIMIT 0))` with null over an empty `t(a INTEGER NOT NULL)`, while sqlite_orm
// types the subquery as its column — an `int64_t` field, a constant — and read that NULL back as 0.
// The widening goes where the column type holds no NULL and the select may answer no row.
// Values checked in "runtime: a scalar subquery over no row reads the NULL back".
TEST_CASE("codegen: a scalar subquery that may answer no row is generated as as_optional") {
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT a FROM t) FROM u;")
                .code == "auto rows = storage.select(as_optional(select(&T::a)), from<U>());");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT t.a FROM t) FROM u;")
                .code == "auto rows = storage.select(as_optional(select(&T::a)), from<U>());");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT 'x' FROM t) FROM u;")
                .code == "auto rows = storage.select(as_optional(select(\"x\", from<T>())), from<U>());");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT a FROM "
                                "t WHERE a > 1) FROM u;")
                .code == "auto rows = storage.select(as_optional(select(&T::a, where(c(&T::a) > 1))), from<U>());");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT "
                                "count(*) FROM t LIMIT 0) FROM u;")
                .code == "auto rows = storage.select(as_optional(select(count<T>(), limit(0))), from<U>());");
    REQUIRE(generate("SELECT (SELECT 1 WHERE 0);") == "auto rows = storage.select(as_optional(select(1, where(0))));");
    REQUIRE(generate("SELECT (SELECT 1 LIMIT 0);") == "auto rows = storage.select(as_optional(select(1, limit(0))));");
    // The NULL of the inner subquery reaches the outer one as its result column, and one
    // `as_optional` at the outermost subquery is what the caller reads it through.
    REQUIRE(generateLastOfBatch("CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT (SELECT "
                                "a FROM t) FROM u) FROM u;")
                .code == "auto rows = storage.select(as_optional(select(select(&T::a), from<U>())), from<U>());");
}

// An aggregate query with no GROUP BY answers exactly one row however many it reads, and a select
// with no FROM and no WHERE answers one row too: sqlite3 3.51 answers `(SELECT count(*) FROM t)`
// and `(SELECT count(*) WHERE 0)` with 0 over an empty `t`. A column whose field already holds an
// optional, and a call sqlite_orm types nullably, carry the NULL of an empty rowset on their own.
TEST_CASE("codegen: a scalar subquery that answers a row or a nullable type is left plain") {
    REQUIRE(
        generateLastOfBatch(
            "CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT count(*) FROM t) FROM u;")
            .code == "auto rows = storage.select(select(count<T>()), from<U>());");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT "
                                "count(*) + 1 FROM t) FROM u;")
                .code == "auto rows = storage.select(select(count<T>() + 1), from<U>());");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(a INTEGER NOT NULL); CREATE TABLE u(x INTEGER); SELECT (SELECT max(a) FROM t) FROM u;")
                .code == "auto rows = storage.select(select(max(&T::a)), from<U>());");
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(a INTEGER); CREATE TABLE u(x INTEGER); SELECT (SELECT a FROM t) FROM u;")
            .code == "auto rows = storage.select(select(&T::a), from<U>());");
    REQUIRE(generate("SELECT (SELECT count(*) WHERE 0);") == "auto rows = storage.select(select(count(), where(0)));");
    REQUIRE(generate("SELECT (SELECT 1);") == "auto rows = storage.select(select(1));");
}

// A NaN is the one value SQLite has no storage class for, so it stores one as NULL: `+`, `-` and
// `*` answer NULL as soon as the double they compute in runs into one — `SELECT typeof(0 * (1e300
// * 1e300))` and `SELECT typeof(1e300 * 1e300 - 1e300 * 1e300)` are both null in sqlite3 3.51 —
// however spelled out their operands are, the way `1 / 0` is. sqlite_orm types the arithmetic
// operators `double`, so that row used to reach the caller as 0. It takes an infinity to reach a
// NaN, and only a value the SQL no longer spells out, one a computation can overflow into, or a
// decimal literal whose own text runs past the double range, counts as one: an INTEGER answer is
// finite whatever its magnitude, and a finite number spelled out stays finite, so `1e300 * 1e300`
// (Inf, a REAL SQLite carries), `9e999`, `0 * 1e300`, `1.5 + 2.5`, `(1 + 2) * 0` and a zero times a
// comparison or a bitwise result are left plain. Values checked in "runtime: an arithmetic result
// column that overflows into a NaN reads the NULL back".
TEST_CASE("codegen: an arithmetic result column that can overflow into a NaN is widened") {
    REQUIRE(generate("SELECT 0 * (1e300 * 1e300);") ==
            "auto rows = storage.select(as_optional(c(0) * (c(1e300) * 1e300)));");
    REQUIRE(generate("SELECT 0.0 * (1e300 * 1e300);") ==
            "auto rows = storage.select(as_optional(c(0.0) * (c(1e300) * 1e300)));");
    REQUIRE(generate("SELECT (1e300 * 1e300) * 0;") ==
            "auto rows = storage.select(as_optional(c(1e300) * 1e300 * 0));");
    REQUIRE(generate("SELECT 1e300 * 1e300 - 1e300 * 1e300;") ==
            "auto rows = storage.select(as_optional(c(1e300) * 1e300 - c(1e300) * 1e300));");
    REQUIRE(generate("SELECT 1e300 * 1e300 + -1e300 * 1e300;") ==
            "auto rows = storage.select(as_optional(c(1e300) * 1e300 + c(-1e300) * 1e300));");
    REQUIRE(generate("SELECT (1e300 * 1e300) / (1e300 * 1e300);") ==
            "auto rows = storage.select(as_optional(c(1e300) * 1e300 / (c(1e300) * 1e300)));");
    // SQLite reads a number off the bytes of a blob the way it reads one off a string, and the
    // bytes of `x'41'` read back as 0, so this column is NULL too.
    REQUIRE(generate("SELECT x'41' * (1e300 * 1e300);") ==
            "auto rows = storage.select(as_optional(c(std::vector<char>{'\\x41'}) * (c(1e300) * 1e300)));");
    // A decimal literal whose exponent runs past the double range is an infinity of its own, and
    // it is read out of the literal's text rather than out of an int64 it does not fit, so these
    // pin the text-to-double path the two cells above reach through a magnitude bound instead.
    REQUIRE(generate("SELECT 9e999 - 9e999;") ==
            "auto rows = storage.select(as_optional(c(std::numeric_limits<double>::infinity()) - "
            "std::numeric_limits<double>::infinity()));");
    REQUIRE(generate("SELECT 0 * 9e999;") ==
            "auto rows = storage.select(as_optional(c(0) * std::numeric_limits<double>::infinity()));");
    REQUIRE(generate("SELECT 1.0e400 - 1.0e400;") ==
            "auto rows = storage.select(as_optional(c(std::numeric_limits<double>::infinity()) - "
            "std::numeric_limits<double>::infinity()));");
    REQUIRE(generate("SELECT -9e999 + 9e999;") ==
            "auto rows = storage.select(as_optional(c(-std::numeric_limits<double>::infinity()) + "
            "std::numeric_limits<double>::infinity()));");
    // COLLATE decides how a value compares, not what the value is, so the literal under one is
    // read as the literal it is: a zero next to an infinity still reaches the NaN, a one does not.
    REQUIRE(generate("SELECT (0 COLLATE BINARY) * (1e300 * 1e300);") ==
            "auto rows = storage.select(as_optional(c(0) * (c(1e300) * 1e300)));");
    REQUIRE(generate("SELECT 0 * (9e999 COLLATE BINARY);") ==
            "auto rows = storage.select(as_optional(c(0) * std::numeric_limits<double>::infinity()));");
    REQUIRE(generate("SELECT (1 COLLATE BINARY) * (1e300 * 1e300);") ==
            "auto rows = storage.select(c(1) * (c(1e300) * 1e300));");
    REQUIRE(generate("SELECT 1e300 * 1e300;") == "auto rows = storage.select(c(1e300) * 1e300);");
    REQUIRE(generate("SELECT 9e999;") == "auto rows = storage.select(std::numeric_limits<double>::infinity());");
    REQUIRE(generate("SELECT 0 * 1e300;") == "auto rows = storage.select(c(0) * 1e300);");
    REQUIRE(generate("SELECT 1.5 + 2.5;") == "auto rows = storage.select(c(1.5) + 2.5);");
    REQUIRE(generate("SELECT (1 + 2) * 0;") == "auto rows = storage.select((c(1) + 2) * 0);");
    REQUIRE(generate("SELECT 0 * (1 < 2);") == "auto rows = storage.select(c(0) * (c(1) < 2));");
    REQUIRE(generate("SELECT 0 * (1 & 2);") == "auto rows = storage.select(c(0) * (c(1) & 2));");
}

// A NULL test and an EXISTS answer over a NULL operand too, so an operator built on one of them has
// no NULL to report either and keeps the type sqlite_orm gives it. Checked against sqlite3 3.45.1
// over `users(a INTEGER)` holding one NULL row: 2, 1, 0, 2, '1x', -2 — no NULL among them. (The
// `~` form has no sqlite_orm overload and does not compile, which is a separate gap and not what
// this widening rule decides.) The CAST around a NULL test under a binary operator is the grouping
// the serialized SQL needs, spelled out in
// "codegen: a predicate under an operator is cast to stay one SQL term"; the one around the whole
// `~` column is the int64 widening of "codegen: a bitwise result column is cast to an int64_t".
TEST_CASE("codegen: an operator over a NULL test or an EXISTS is not widened") {
    REQUIRE(generate("SELECT (a IS NULL) + 1 FROM users;") ==
            "auto rows = storage.select(cast<int64_t>(is_null(&Users::a)) + 1);");
    REQUIRE(generate("SELECT (a IS NOT NULL) + 1 FROM users;") ==
            "auto rows = storage.select(cast<int64_t>(is_not_null(&Users::a)) + 1);");
    REQUIRE(generate("SELECT NOT (a IS NULL) FROM users;") == "auto rows = storage.select(not (is_null(&Users::a)));");
    // The CAST around the EXISTS is what lets `+` compile at all ("codegen: an EXISTS under an
    // arithmetic, ordering or bit operator is cast to a bool"); it widens nothing.
    REQUIRE(generate("SELECT EXISTS(SELECT 1) + 1 FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(1))) + 1, from<Users>());");
    REQUIRE(generate("SELECT (a IS NULL) || 'x' FROM users;") ==
            "auto rows = storage.select(cast<int64_t>(is_null(&Users::a)) || \"x\");");
    REQUIRE(generate("SELECT ~(a IS NULL) FROM users;") ==
            "auto rows = storage.select(cast<int64_t>(~(is_null(&Users::a))));");
}

// sqlite_orm types a BETWEEN, an IN, a LIKE and a GLOB — and the `negated_condition_t` a NOT form
// comes out as — `bool`, a CAST the very type the CAST asks for, and a call of a built-in function
// the return type that function declares. None of those holds a NULL, so a NULL row reached the
// caller as false / "" / 0 where sqlite3 3.51 answers NULL. Values checked in "runtime: a result
// column typed by a predicate, a CAST or a function call reads the NULL back".
TEST_CASE("codegen: a result column typed by a predicate, a CAST or a function call is widened") {
    REQUIRE(generate("SELECT a BETWEEN 1 AND 9 FROM users;") ==
            "auto rows = storage.select(as_optional(between(&Users::a, 1, 9)));");
    REQUIRE(generate("SELECT a NOT BETWEEN 1 AND 9 FROM users;") ==
            "auto rows = storage.select(as_optional(!between(&Users::a, 1, 9)));");
    REQUIRE(generate("SELECT a IN (1, 7) FROM users;") ==
            "auto rows = storage.select(as_optional(in(&Users::a, {1, 7})));");
    REQUIRE(generate("SELECT a NOT IN (1, 7) FROM users;") ==
            "auto rows = storage.select(as_optional(not_in(&Users::a, {1, 7})));");
    // What a subquery holds is not spelled out in the SQL, so the right-hand side alone makes the
    // test nullable: `1 IN (SELECT a)` is NULL over a NULL row.
    REQUIRE(generate("SELECT a IN (SELECT 1) FROM users;") ==
            "auto rows = storage.select(as_optional(in(&Users::a, select(1))));");
    REQUIRE(generate("SELECT a LIKE 'x' FROM users;") ==
            "auto rows = storage.select(as_optional(like(&Users::a, \"x\")));");
    REQUIRE(generate("SELECT a GLOB 'x' FROM users;") ==
            "auto rows = storage.select(as_optional(glob(&Users::a, \"x\")));");
    // A NULL escape character answers NULL too: `'x' LIKE 'y' ESCAPE NULL` is NULL, not an error.
    REQUIRE(generate("SELECT 'x' LIKE 'y' ESCAPE a FROM users;") ==
            "auto rows = storage.select(as_optional(like(\"x\", \"y\", &Users::a)));");
    REQUIRE(generate("SELECT 'x' LIKE 'y' ESCAPE '!' FROM users;") ==
            "auto rows = storage.select(like(\"x\", \"y\", \"!\"), from<Users>());");
    REQUIRE(generate("SELECT CAST(a AS TEXT) FROM users;") ==
            "auto rows = storage.select(as_optional(cast<std::string>(&Users::a)));");
    REQUIRE(generate("SELECT CAST(a AS INTEGER) FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(&Users::a)));");
    REQUIRE(generate("SELECT length(a) FROM users;") == "auto rows = storage.select(as_optional(length(&Users::a)));");
    REQUIRE(generate("SELECT upper(a) FROM users;") == "auto rows = storage.select(as_optional(upper(&Users::a)));");
    // An aggregate SQLite answers NULL for over an empty rowset is widened whatever its argument
    // holds: `SELECT avg(1) FROM users` over no rows is NULL.
    REQUIRE(generate("SELECT avg(1) FROM users;") == "auto rows = storage.select(as_optional(avg(1)), from<Users>());");
    REQUIRE(generate("SELECT group_concat(a) FROM users;") ==
            "auto rows = storage.select(as_optional(group_concat(&Users::a)));");
    // Only the top-level node of a result column decides the type the row is read back with, and a
    // function call SQLite propagates a NULL through makes the operator over it nullable too.
    REQUIRE(generate("SELECT length(a) + 1 FROM users;") ==
            "auto rows = storage.select(as_optional(length(&Users::a) + 1));");
}

// sqlite_orm types COALESCE, IFNULL, NULLIF and IIF as the common C++ type of their arguments, and
// a result column read back through such a call names a type only where the arguments reduce to
// one. Where they do not, the call spells the type it is read back through — `std::string`, or
// `std::vector<char>` where a BLOB takes part — and the report says so: that type carries every
// storage class, but it carries a number as its digits rather than as the number sqlite_orm would
// have deduced. The report belongs to the result column, which is where a type is read back at
// all; a call in a WHERE spells the same type and reports nothing, since nothing reads it.
// The anchor is the name the call is written under, the text the message repeats.
TEST_CASE("codegen: a result column typed by the common type of its arguments reports the type it spells") {
    const auto typeWarning = [](std::string_view name,
                                std::string_view resultType,
                                std::string_view first,
                                std::string_view second,
                                size_t column) {
        const bool blob = resultType == "std::vector<char>";
        return std::vector<CodegenWarning>{
            {"result column computed with `" + std::string(name) + "` comes back as " + (blob ? "bytes" : "text") +
                 ": sqlite_orm types the call as the common C++ type of its arguments, and " + std::string(first) +
                 " next to " + std::string(second) + " has none, so the call is generated as `" + std::string(name) +
                 "<" + std::string(resultType) + ">(…)` — a number comes back as " +
                 (blob ? "the bytes of its digits" : "its digits") +
                 ". Spell the result type the call answers with where it is known",
             SourceLocation{1, column},
             name.size()}};
    };

    auto result = generateFull("SELECT coalesce('x', 1);");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(\"x\", 1));");
    REQUIRE(result.warnings == typeWarning("coalesce", "std::string", "a `const char*`", "an `int`", 8));

    result = generateFull("SELECT ifnull('x', 2);");
    REQUIRE(result.code == "auto rows = storage.select(ifnull<std::string>(\"x\", 2));");
    REQUIRE(result.warnings == typeWarning("ifnull", "std::string", "a `const char*`", "an `int`", 8));

    // NULLIF is NULL whenever its two arguments are equal, and the `std::optional` sqlite_orm
    // wrapped its deduced type in is gone with that type, so the widening of a result column that
    // can be NULL is what carries the NULL now. SQLite answers NULLIF with its first argument or
    // with NULL, never with the second one, so the type spelled is the first argument's and the
    // text read back is the text the call answers: there is nothing lost to report.
    result = generateFull("SELECT nullif('x', 1);");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<std::string>(\"x\", 1)));");
    REQUIRE(result.warnings.empty());

    // The same goes for a number first: `typeof(nullif(1, 'x'))` is `integer` (sqlite3 3.51), and
    // the number is read back as itself, not as its digits.
    result = generateFull("SELECT nullif(1, 'x');");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<int>(1, \"x\")));");
    REQUIRE(result.warnings.empty());

    result = generateFull("SELECT nullif(2.5, x'01');");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<double>(2.5, std::vector<char>{'\\x01'})));");
    REQUIRE(result.warnings.empty());

    result = generateFull("SELECT nullif(x'01', 1);");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(nullif<std::vector<char>>(std::vector<char>{'\\x01'}, 1)));");
    REQUIRE(result.warnings.empty());

    // Two nullable columns of different types have no common type either; the first one's number
    // is still what the call answers.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL); SELECT nullif(i, r), nullif(r, i) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(columns(as_optional(nullif<int64_t>(&T::i, &T::r)), "
                           "as_optional(nullif<double>(&T::r, &T::i))));");
    REQUIRE(result.warnings.empty());

    result = generateFull("SELECT iif(1, 'x', 2);");
    REQUIRE(result.code == "auto rows = storage.select(iif<std::string>(1, \"x\", 2));");
    REQUIRE(result.warnings == typeWarning("iif", "std::string", "a `const char*`", "an `int`", 8));

    // A NULL carries no value of its own, so where every other argument carries a number the call
    // is read back as that number and there is nothing lost to report.
    result = generateFull("SELECT coalesce(NULL, 1);");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int>(nullptr, 1));");
    REQUIRE(result.warnings.empty());

    // A text among the values is not a number, and the text fallback is reported as ever.
    result = generateFull("SELECT coalesce(NULL, 1, 'x');");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullptr, 1, \"x\"));");
    REQUIRE(result.warnings == typeWarning("coalesce", "std::string", "a `std::nullptr_t`", "an `int`", 8));

    result = generateFull("SELECT coalesce(x'41', 1);");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::vector<char>>(std::vector<char>{'\\x41'}, 1));");
    REQUIRE(result.warnings == typeWarning("coalesce", "std::vector<char>", "a `std::vector<char>`", "an `int`", 8));

    // The name is repeated as it is written, and the call is located at it.
    result = generateFull("SELECT 1, COALESCE('x', 1);");
    REQUIRE(result.code == "auto rows = storage.select(columns(1, coalesce<std::string>(\"x\", 1)));");
    REQUIRE(result.warnings == typeWarning("coalesce", "std::string", "a `const char*`", "an `int`", 11));

    // A quoted name is the same call, and the underline covers the name with its quotes.
    result = generateFull("SELECT 1, \"COALESCE\"('x', 1);");
    REQUIRE(result.code == "auto rows = storage.select(columns(1, coalesce<std::string>(\"x\", 1)));");
    auto quotedWarnings = typeWarning("coalesce", "std::string", "a `const char*`", "an `int`", 11);
    quotedWarnings.at(0).length = 10;
    REQUIRE(result.warnings == quotedWarnings);
}

// A column argument is read back as the field the generated struct declares for it, so the schema
// of the batch is what types it. Two fields of one kind reduce to one type — an `int64_t` next to
// a `double` is a `double` for `std::common_type` — but two `std::optional`s of different types do
// not: each converts to the other, which leaves neither of them the common one.
// `std::optional<bool>` is the exception, and it is the `bool` that makes it one: a `bool` is
// constructible from any `std::optional` through its explicit `operator bool`, which rules the
// conversion INTO the `std::optional<bool>` out and leaves the single direction. All four checked
// against the pinned headers.
TEST_CASE("codegen: a result column over schema columns of two C++ types spells the type it is read as") {
    auto result = generateLastOfBatch("CREATE TABLE t(b TEXT, i INTEGER); SELECT coalesce(b, 1) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(&T::b, 1));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<std::string>` next to an `int` has none, "
            "so the call is generated as `coalesce<std::string>(…)` — a number comes back as its digits. Spell the "
            "result type the call answers with where it is known");

    // Two nullable fields of different types, which is two `std::optional`s with no common type.
    // Both carry a number, but an `int64_t` and a `double` carry nothing of each other — a double
    // loses every integer past 2^53, an int64_t the fractional part of a REAL — so the pair has no
    // number above it and is read back as text, which renders both as SQLite prints them.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL); SELECT coalesce(i, r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(&T::i, &T::r)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<int64_t>` next to a column typed "
            "`std::optional<double>` has none, so the call is generated as `coalesce<std::string>(…)` — a number "
            "comes back as its digits. Spell the result type the call answers with where it is known");

    // The `int` of a 32-bit integer constant is carried by a `double` exactly, so that pair keeps
    // its number where the `int64_t` one does not.
    result = generateLastOfBatch("CREATE TABLE t(r REAL); SELECT coalesce(NULL, 1, r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<double>(nullptr, 1, &T::r));");
    REQUIRE(result.warnings.empty());

    // And a 64-bit integer constant next to a REAL one is the same sibling pair, read as text.
    result = generateLastOfBatch("SELECT coalesce(NULL, 9007199254740993, 1.5);");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullptr, 9007199254740993, "
                           "1.5));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a `std::nullptr_t` next to a 64-bit integer constant has none, so the "
            "call is generated as `coalesce<std::string>(…)` — a number comes back as its digits. Spell the result "
            "type the call answers with where it is known");

    // A nullable text beside a nullable number is not two numbers, and reads back as text.
    result = generateLastOfBatch("CREATE TABLE t(b TEXT, r REAL); SELECT coalesce(b, r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(&T::b, &T::r)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<std::string>` next to a column typed "
            "`std::optional<double>` has none, so the call is generated as `coalesce<std::string>(…)` — a number "
            "comes back as its digits. Spell the result type the call answers with where it is known");

    // The same two types NOT NULL are two plain arithmetic types, which reduce to one.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER NOT NULL, r REAL NOT NULL); SELECT coalesce(i, r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce(&T::i, &T::r)));");
    REQUIRE(result.warnings.empty());

    // And so does a nullable field next to an `std::optional<bool>`.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, f BOOLEAN); SELECT coalesce(i, f) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&T::i, &T::f));");
    REQUIRE(result.warnings.empty());

    // An `std::optional<bool>` next to a plain number has a common type too, but it is the
    // `std::optional<bool>`, which reads the number back as a `bool`. The call spells the number.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER NOT NULL, f BOOLEAN); SELECT coalesce(i, f) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<int64_t>(&T::i, &T::f)));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(f BOOLEAN); SELECT coalesce(f, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<double>(&T::f, 2.5));");
    REQUIRE(result.warnings.empty());

    // So is any other `std::optional` next to a wider plain number: `coalesce(&T::i, 2.5)` is an
    // `std::optional<int64_t>`, which reads the 2.5 back as 2. The call spells the `double`
    // sqlite_orm gives the same call over a NOT NULL column.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER); SELECT coalesce(i, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<double>(&T::i, 2.5));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(i INTEGER); SELECT ifnull(i, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(ifnull<double>(&T::i, 2.5));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(i INTEGER NOT NULL); SELECT coalesce(i, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&T::i, 2.5));");
    REQUIRE(result.warnings.empty());

    // A NULLIF answers with its first argument alone, so only a first argument narrowed by the
    // second one is spelled.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER); SELECT nullif(i, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(nullif(&T::i, 2.5));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(i INTEGER); SELECT nullif(2.5, i) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<double>(2.5, &T::i)));");
    REQUIRE(result.warnings.empty());

    // An `std::optional<bool>` first keeps the spelled NULLIF it had: the unspelled
    // `nullif(&T::b, 7)` is an `std::optional<std::optional<bool>>` in the pinned headers.
    result = generateLastOfBatch("CREATE TABLE t(b BOOLEAN); SELECT nullif(b, 7) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<bool>(&T::b, 7)));");
    REQUIRE(result.warnings.empty());

    // The branches of an IIF reduce the same way, and so does every argument of a longer COALESCE:
    // `iif<double>` reads back the 2.5 sqlite3 3.51 answers over a zero `c`.
    result = generateLastOfBatch("CREATE TABLE t(c INTEGER, i INTEGER); SELECT iif(c, i, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(iif<double>(&T::c, &T::i, 2.5)));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, n INTEGER NOT NULL); SELECT coalesce(i, n, 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<double>(&T::i, &T::n, 2.5));");
    REQUIRE(result.warnings.empty());

    // A pair with no common type is the one reported, even after a narrowing pair: the
    // `std::optional<int64_t>` next to the 2.5 has one, the text next to either has none.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER); SELECT coalesce(i, 2.5, 'z') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(&T::i, 2.5, \"z\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<int64_t>` next to a `const char*` has "
            "none, so the call is generated as `coalesce<std::string>(…)` — a number comes back as its digits. "
            "Spell the result type the call answers with where it is known");

    // A plain number no wider than the `std::optional` one loses nothing in it.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER); SELECT coalesce(i, 7) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&T::i, 7));");
    REQUIRE(result.warnings.empty());

    // A plain `bool` next to it keeps the `std::optional<bool>`, which loses nothing, and so does
    // a plain `bool` next to a nullable number, whose common type is the nullable number.
    result = generateLastOfBatch("CREATE TABLE t(b BOOLEAN NOT NULL, f BOOLEAN); SELECT coalesce(b, f) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&T::b, &T::f));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(b BOOLEAN NOT NULL, i INTEGER); SELECT coalesce(b, i) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&T::b, &T::i));");
    REQUIRE(result.warnings.empty());

    // The two plain types reduce to the `int64_t`.
    result =
        generateLastOfBatch("CREATE TABLE t(i INTEGER NOT NULL, b BOOLEAN NOT NULL); SELECT coalesce(i, b) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce(&T::i, &T::b)));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(bl BLOB, i INTEGER); SELECT coalesce(bl, i) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::vector<char>>(&T::bl, &T::i)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as bytes: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<std::vector<char>>` next to a column "
            "typed `std::optional<int64_t>` has none, so the call is generated as `coalesce<std::vector<char>>(…)` "
            "— a number comes back as the bytes of its digits. Spell the result type the call answers with where "
            "it is known");

    // A WHERE spells the same call and reports nothing: no row is read back through it.
    result = generateLastOfBatch("CREATE TABLE t(b TEXT, i INTEGER); SELECT i FROM t WHERE coalesce(b, 1) = 2;");
    REQUIRE(result.code == "auto rows = storage.select(&T::i, where(coalesce<std::string>(&T::b, 1) == 2));");
    REQUIRE(result.warnings.empty());

    // A column name two tables declare is typed by the struct the reference comes out a member
    // of — the source the select reads — and not by whichever table happens to declare the name.
    result = generateLastOfBatch("CREATE TABLE t(b TEXT); CREATE TABLE u(b INTEGER); SELECT coalesce(b, 1) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(&T::b, 1));");
    REQUIRE(result.warnings.size() == 1);

    // The same two tables and the same call over the other source: `&U::b` is an
    // `std::optional<int64_t>`, which has a common type with the `int`, so nothing is spelled.
    result = generateLastOfBatch("CREATE TABLE t(b TEXT); CREATE TABLE u(b INTEGER); SELECT coalesce(b, 1) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&U::b, 1));");
    REQUIRE(result.warnings.empty());
}

// A call that spells its result type — a NULLIF typed by its first argument, a `json_extract` —
// is typed exactly as spelled, and a call around it reduces with that type: an `int64_t` next to
// a `const char*` has no common type wherever it comes from. Checked against the pinned headers:
// `coalesce(nullif<int64_t>(&T::a, "x"), "y")` does not compile, the `coalesce<std::string>` does.
TEST_CASE("codegen: a call around a call that spells its result type reduces with that type") {
    const std::string schema = "CREATE TABLE t(a INTEGER NOT NULL, i INTEGER, r REAL); ";
    const auto warning = [](std::string_view name, std::string_view first, std::string_view second) {
        return "result column computed with `" + std::string(name) +
               "` comes back as text: sqlite_orm types the call as the common C++ type of its arguments, and " +
               std::string(first) + " next to " + std::string(second) + " has none, so the call is generated as `" +
               std::string(name) +
               "<std::string>(…)` — a number comes back as its digits. Spell the result type the call answers "
               "with where it is known";
    };

    auto result = generateLastOfBatch(schema + "SELECT coalesce(nullif(a, 'x'), 'y') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullif<int64_t>(&T::a, \"x\"), \"y\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message == warning("coalesce", "a `nullif` call typed `int64_t`", "a `const char*`"));

    result = generateLastOfBatch(schema + "SELECT ifnull(nullif(a, 'x'), 'y') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(ifnull<std::string>(nullif<int64_t>(&T::a, \"x\"), \"y\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message == warning("ifnull", "a `nullif` call typed `int64_t`", "a `const char*`"));

    result = generateLastOfBatch(schema + "SELECT iif(1, nullif(a, 'x'), 'y') FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(iif<std::string>(1, nullif<int64_t>(&T::a, \"x\"), \"y\")));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message == warning("iif", "a `nullif` call typed `int64_t`", "a `const char*`"));

    // The outer NULLIF answers with the inner one, so it is typed by it too, and nothing is lost.
    result = generateLastOfBatch(schema + "SELECT nullif(nullif(a, 'x'), 'y') FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(nullif<int64_t>(nullif<int64_t>(&T::a, \"x\"), \"y\")));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(schema + "SELECT coalesce(nullif(i, r), 'y') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullif<int64_t>(&T::i, &T::r), \"y\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message == warning("coalesce", "a `nullif` call typed `int64_t`", "a `const char*`"));

    // An `int64_t` next to a `double` has a common type, and the call spells none.
    result = generateLastOfBatch(schema + "SELECT coalesce(nullif(i, 'x'), 2.5) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(nullif<int64_t>(&T::i, \"x\"), 2.5));");
    REQUIRE(result.warnings.empty());

    result = generateFull("SELECT coalesce(nullif(1, 'x'), 'y');");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullif<int>(1, \"x\"), \"y\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message == warning("coalesce", "a `nullif` call typed `int`", "a `const char*`"));

    result = generateFull("SELECT coalesce(json_extract('{\"x\":5}', '$.x'), 1);");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>("
                           "json_extract<std::string>(\"{\\\"x\\\":5}\", \"$.x\"), 1));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            warning("coalesce", "a `json_extract` call typed `std::string`", "an `int`"));
}

// sqlite_orm declares `sum`, `max`, `min`, `abs` and the other nullable aggregates `std::unique_ptr`,
// and `std::common_type` reduces such a pointer with no plain value, so COALESCE, IFNULL, NULLIF and
// IIF over one have no result type at all — `column_result_t<…over_t…>` has no `type`, whether the
// call is written plainly, with a FILTER, with an OVER, or as the one column of a scalar subquery.
// The call spells the type the value is read back as instead. SQLite answers `sum` and `abs` of an
// integer with an integer (`typeof(sum(b))` is `integer`, 3.51), so those spell the integer.
TEST_CASE("codegen: a call over an std::unique_ptr aggregate spells the type it is read as") {
    const std::string schema = "CREATE TABLE t(a INTEGER, b TEXT); CREATE TABLE u(b INTEGER, c TEXT); ";
    auto result = generateLastOfBatch(schema + "SELECT coalesce(sum(b) OVER (ORDER BY b), 1) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int64_t>(sum(&U::b).over(order_by(&U::b)), 1));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(schema + "SELECT coalesce((SELECT sum(b) OVER (ORDER BY b) FROM u), 1) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int64_t>(select(sum(&U::b).over(order_by(&U::b))), 1), "
                           "from<U>());");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(schema + "SELECT coalesce(max(b), 1) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int64_t>(max(&U::b), 1));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(schema + "SELECT coalesce(sum(b) FILTER (WHERE b > 0), 1) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int64_t>(sum(&U::b).filter(where(c(&U::b) > 0)), 1));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(schema + "SELECT ifnull(max(c) OVER (), 'x') FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(ifnull<std::string>(max(&U::c).over(), \"x\"));");
    REQUIRE(result.warnings.size() == 1);

    result = generateLastOfBatch(schema + "SELECT nullif(sum(b) OVER (), 0) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<int64_t>(sum(&U::b).over(), 0)));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(schema + "SELECT iif(b > 0, abs(b), 0) FROM u;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(iif<int64_t>(c(&U::b) > 0, sqlite_orm::abs(&U::b), 0)));");
    REQUIRE(result.warnings.empty());

    // A `sum` next to a text: no number takes both, so the call is read back as text and says so.
    result = generateLastOfBatch(schema + "SELECT coalesce(sum(b) OVER (), c) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(sum(&U::b).over(), &U::c)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a `sum` call typed `std::unique_ptr<double>` next to a column typed "
            "`std::optional<std::string>` has none, so the call is generated as `coalesce<std::string>(…)` — a "
            "number comes back as its digits. Spell the result type the call answers with where it is known");

    // The pointer makes the call spell its type, but the type spelled is the common one of the values
    // the arguments hold, as sqlite_orm reduces them without a pointer: an `int64_t` next to a
    // `double` is the `double`, and an `avg` next to a `sum` is typed by the `double` `avg` declares.
    const std::string realSchema = "CREATE TABLE u(b INTEGER, c TEXT, r REAL); ";
    result = generateLastOfBatch(realSchema + "SELECT coalesce(sum(b), 1.5) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<double>(sum(&U::b), 1.5));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(realSchema + "SELECT coalesce(max(b), max(r)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<double>(max(&U::b), max(&U::r))));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(realSchema + "SELECT coalesce(sum(b), sum(c)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<double>(sum(&U::b), sum(&U::c))));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(realSchema + "SELECT nullif(avg(b) OVER (), sum(b) OVER ()) FROM u;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(nullif<double>(avg(&U::b).over(), sum(&U::b).over())));");
    REQUIRE(result.warnings.empty());

    // Any built-in the pinned headers declare one plain type for counts as such a value: `length` is
    // an `int`, `round` a `double`, `lower` an `std::string` and `randomblob` an `std::vector<char>`.
    result = generateLastOfBatch(realSchema + "SELECT coalesce(sum(b), length(c)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<int64_t>(sum(&U::b), length(&U::c))));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(realSchema + "SELECT coalesce(sum(b), count(*)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int64_t>(sum(&U::b), count<U>()));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(realSchema + "SELECT ifnull(max(b), round(r)) FROM u;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(ifnull<double>(max(&U::b), sqlite_orm::round(&U::r))));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(realSchema + "SELECT coalesce(max(c), lower(c)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(max(&U::c), lower(&U::c))));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common C++ "
            "type of its arguments, and a `max` call typed `std::unique_ptr<std::string>` next to a `lower` call typed "
            "`std::string` has none, so the call is generated as `coalesce<std::string>(…)` — a number comes back "
            "as its digits. Spell the result type the call answers with where it is known");

    result = generateLastOfBatch(realSchema + "SELECT coalesce(sum(b), lower(c)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(sum(&U::b), lower(&U::c))));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common C++ "
            "type of its arguments, and a `sum` call typed `std::unique_ptr<double>` next to a `lower` call typed "
            "`std::string` has none, so the call is generated as `coalesce<std::string>(…)` — a number comes back "
            "as its digits. Spell the result type the call answers with where it is known");

    result = generateLastOfBatch(realSchema + "SELECT coalesce(max(b), randomblob(2)) FROM u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::vector<char>>(max(&U::b), randomblob(2)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as bytes: sqlite_orm types the call as the common C++ "
            "type of its arguments, and a `max` call typed `std::unique_ptr<int64_t>` next to a `randomblob` call "
            "typed `std::vector<char>` has none, so the call is generated as `coalesce<std::vector<char>>(…)` — a "
            "number comes back as the bytes of its digits. Spell the result type the call answers with where it is "
            "known");

    // The window functions proper and `count`, `avg`, `total` are declared a plain value and reduce.
    result =
        generateLastOfBatch(schema + "SELECT coalesce(row_number() OVER (), 1), coalesce(count(b) OVER (), 1) FROM u;");
    REQUIRE(result.code ==
            "auto rows = storage.select(columns(coalesce(row_number().over(), 1), coalesce(count(&U::b).over(), 1)));");
}

// The type of a call argument is the type of the field the form the emitter wrote names, so a
// reference the generated code does NOT write as `&T::a` types nothing here — whatever name the
// SQL spells it under. A column of a CTE comes out as `column<cte_0>(…)`, a column of a view of
// the batch as a field of the view's own struct, and a SELECT alias as `get<Alias>()`; none of the
// three is read back through a field of a CREATE TABLE of this batch, and a table that merely
// declares the same name would type the call from a column that is never named in the code. Every
// case here has a same-named schema column of a kind that does NOT reduce with the other argument,
// so the spelling would appear if the schema answered — and the output stays what it is without
// this rule at all.
TEST_CASE("codegen: a call over a column that is not a schema column spells no result type") {
    // What a WITH statement warns about whatever its body holds, and the whole of what these
    // three warn: no result column reports a spelled type, because none is spelled.
    const std::vector<CodegenWarning> withCteWarnings = {
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};

    // A CTE column, named plainly and qualified with the CTE.
    auto result =
        generateLastOfBatch("CREATE TABLE t1(a TEXT NOT NULL); WITH c(a) AS (SELECT 1) SELECT coalesce(a, 1) FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto c__a = colalias_a{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= c__a)), "
                           "select(coalesce(column<cte_0>(c__a), 1)));");
    REQUIRE(result.warnings == withCteWarnings);

    result = generateLastOfBatch(
        "CREATE TABLE t1(a TEXT NOT NULL); WITH c(a) AS (SELECT 1) SELECT coalesce(c.a, 1) FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto c__a = colalias_a{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= c__a)), "
                           "select(coalesce(column<cte_0>(c__a), 1)));");
    REQUIRE(result.warnings == withCteWarnings);

    // The reverse schema, which is the same rule seen from the other side: the CTE holds the text
    // and the table the number, and the model still answers nothing for the CTE column.
    result = generateLastOfBatch(
        "CREATE TABLE t1(a INTEGER NOT NULL); WITH c(a) AS (SELECT 'x') SELECT coalesce(a, 1) FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto c__a = colalias_a{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a\").as(select(\"x\" >>= c__a)), "
                           "select(coalesce(column<cte_0>(c__a), 1)));");
    REQUIRE(result.warnings == withCteWarnings);

    // A column of a view: the batch's schema holds the CREATE TABLEs, so the fields a view's
    // struct is built with are not in it, and `&V::a` is typed by nothing here.
    result = generateLastOfBatch(
        "CREATE TABLE t1(a TEXT NOT NULL); CREATE VIEW v AS SELECT 1 AS a; SELECT coalesce(v.a, 1) FROM v;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&V::a, 1));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(
        "CREATE TABLE t1(a TEXT NOT NULL); CREATE VIEW v AS SELECT 1 AS a; SELECT coalesce(a, 1) FROM v;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce(&V::a, 1));");
    REQUIRE(result.warnings.empty());

    // A SELECT alias, which comes out as `get<Alias>()` and carries the type of the expression it
    // was declared over — here an `int64_t` column — and not the type of the table column that
    // happens to go by the same name.
    result = generateLastOfBatch(
        "CREATE TABLE t(a TEXT NOT NULL, i INTEGER NOT NULL); SELECT i AS a FROM t ORDER BY coalesce(a, 1);");
    REQUIRE(result.code ==
            "auto rows = storage.select(as<colalias_a>(&T::i), order_by(coalesce(get<colalias_a>(), 1)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"SELECT column alias uses sqlite_orm built-in colalias_* types; requires "
                                         "`using namespace sqlite_orm`"}});

    // A table alias is the one qualifier that still names a schema column: the form is
    // `alias_column<alias_a<T>>(&T::b)`, which reads the very field `&T::b` does.
    result = generateLastOfBatch("CREATE TABLE t(b TEXT NOT NULL); SELECT coalesce(u.b, 1) FROM t u;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(alias_column<alias_a<T>>(&T::b), 1));");
    REQUIRE(result.warnings.size() == 1);
}

// A scalar subquery carries a scope of its own: the sources ITS select names, which are not the
// ones the outer select stands in. The decision the outer result column makes about it — whether
// the row needs an `as_optional` around it, which is the type the call is read back as — is
// therefore answered over the nested FROM clause, and the argument is typed from the field the
// generated code actually writes. Asking the outer scope resolved a name of the inner select to a
// same-named column of an outer table and answered a clash that is not there; both versions
// compile, so the difference only ever shows up in the row type the caller gets.
TEST_CASE("codegen: a call inside a scalar subquery is typed by the subquery's own sources") {
    // `a` is `u`'s TEXT column, which reduces with the `'x'` beside it: no spelled type, and the
    // nullability stays sqlite_orm's own. The outer `t.a` is an `int64_t` column of the same name,
    // and answering from it would have spelled `<std::string>` and widened the row.
    auto result = generateLastOfBatch(
        "CREATE TABLE t(a INTEGER); CREATE TABLE u(a TEXT); SELECT (SELECT coalesce(a, 'x') FROM u) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(select(coalesce(&U::a, \"x\")), from<T>());");
    REQUIRE(result.warnings.empty());

    // The same over the qualified spelling, and over a table alias, whose base struct is the one
    // the `alias_column<…>` form reads.
    result = generateLastOfBatch(
        "CREATE TABLE t(a INTEGER); CREATE TABLE u(a TEXT); SELECT (SELECT coalesce(u.a, 'x') FROM u) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(select(coalesce(&U::a, \"x\")), from<T>());");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(
        "CREATE TABLE t(a INTEGER); CREATE TABLE u(a TEXT); SELECT (SELECT coalesce(a, 'x') FROM u AS w) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(select(coalesce(alias_column<alias_a<U>>(&U::a), \"x\")), from<T>());");
    REQUIRE(result.warnings.empty());

    // And the other direction: where the nested scope is the one with the clash, the call spells
    // its type and the row is widened around it, exactly as an ordinary result column is.
    result = generateLastOfBatch(
        "CREATE TABLE t(a INTEGER); CREATE TABLE u(b TEXT); SELECT (SELECT coalesce(b, 1) FROM u) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(select(coalesce<std::string>(&U::b, 1))), from<T>());");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch(
        "CREATE TABLE t(a INTEGER); CREATE TABLE u(b TEXT); SELECT (SELECT coalesce(b, 1) FROM u AS w) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(select(coalesce<std::string>("
                           "alias_column<alias_a<U>>(&U::b), 1))), from<T>());");
    REQUIRE(result.warnings.empty());

    // Over a join, the reference is a member of the struct of the source declaring the name — `y`
    // of `v` comes out `&V::y`, not `&U::y`, a field `u` does not have (card 491) — so the type is
    // taken from `v`'s TEXT column, and the call spells it as over a single source.
    result = generateLastOfBatch("CREATE TABLE t(z INT); CREATE TABLE u(x TEXT, k INT); CREATE TABLE v(y TEXT, k INT); "
                                 "SELECT (SELECT coalesce(y, 1) FROM u JOIN v ON u.k=v.k) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(select(coalesce<std::string>(&V::y, 1), "
                           "join<V>(on(c(&U::k) == &V::k)))), from<T>());");
    REQUIRE(result.warnings.empty());

    // A CTE of the statement shadowing a table of the batch: the nested scope reads the CTE, whose
    // column comes out as `column<cte_0>(…)` and is typed by the SELECT the CTE was built from, so
    // the same-named table column answers nothing for it either. That `int` holds no NULL, so the
    // subquery, NULL over a CTE with no row, is widened as one over a table is (card 766).
    result = generateLastOfBatch("CREATE TABLE c(a TEXT); CREATE TABLE t(z INT); "
                                 "WITH c(a) AS (SELECT 1) SELECT (SELECT coalesce(a, 1) FROM c) FROM t;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto c__a = colalias_a{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= c__a)), "
                           "select(as_optional(select(coalesce(column<cte_0>(c__a), 1))), from<T>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                 "namespace sqlite_orm::literals` scope for `_ctealias`"}});

    // A name the nested FROM declares no column of is a correlated reference: SQLite reads `a` of
    // the outer `t`, the emitter writes it `&T::a`, and so the call is typed from `t` — the clash
    // with 'x' spells its type and widens the row around it, as when the nested scope clashes.
    result = generateLastOfBatch(
        "CREATE TABLE t(a INTEGER); CREATE TABLE u(b TEXT); SELECT (SELECT coalesce(a, 'x') FROM u) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(select(coalesce<std::string>(&T::a, \"x\"), "
                           "from<U>())), from<T>());");
    REQUIRE(result.warnings.empty());
}

// A subquery with no FROM clause of its own reads every column it names off the row of the select
// around it, and sqlite_orm has no form for that: a `select(...)` with no `from<...>()` is
// serialized with a FROM of every table its code names, so `(SELECT b)` under `FROM t` ran as
// `(SELECT "t"."b" FROM "t")` — a subquery over the whole table, answering its first row for every
// row of `t` (sqlite3 3.51 answers each row's own `b`; the values are pinned in "runtime: a
// subquery with no FROM of its own is left out rather than read off the first row"). Any
// expression over such a column is the same select, and so is one that names a table only
// through a subquery nested in it. The statement is left out, the warning underlining the select
// that has no FROM.
TEST_CASE("codegen: a subquery with no FROM of its own that names a table leaves the statement out") {
    const std::string message =
        "a SELECT with no FROM that names a table is not mapped to sqlite_orm: a select(...) with no "
        "from<...>() gets a FROM of every table its code names, and there is no form of it that has none";

    REQUIRE(generateFull("SELECT (SELECT a) FROM users") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 9}, 8}, kStatementNotGenerated}});
    REQUIRE(generateFull("SELECT (SELECT upper(a)) FROM users") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 9}, 15}, kStatementNotGenerated}});
    REQUIRE(generateFull("SELECT (SELECT a || 'k') FROM users") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 9}, 15}, kStatementNotGenerated}});
    REQUIRE(generateFull("SELECT (SELECT max(a, b)) FROM users") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 9}, 16}, kStatementNotGenerated}});
    REQUIRE(generateFull("SELECT (SELECT a WHERE a > 1) FROM users") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 9}, 20}, kStatementNotGenerated}});
    // The same select in every slot a subquery stands in.
    REQUIRE(generateFull("SELECT a FROM users WHERE EXISTS (SELECT a WHERE a > 1)") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 35}, 20}, kStatementNotGenerated}});
    REQUIRE(generateFull("SELECT a FROM users WHERE a IN (SELECT a)") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 33}, 8}, kStatementNotGenerated}});
    REQUIRE(generateFull("SELECT a FROM users WHERE a IN (SELECT 2 UNION SELECT a)") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 48}, 8}, kStatementNotGenerated}});
    // A table named only by a subquery nested in it is collected into its FROM just the same.
    REQUIRE(generateFull("SELECT (SELECT (SELECT a FROM users WHERE a > b)) FROM t") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 9}, 40}, kStatementNotGenerated}});
    // Every level that has no FROM is a select of its own, and each is underlined.
    REQUIRE(generateFull("SELECT (SELECT (SELECT a)) FROM users") ==
            CodeGenResult{{},
                          {},
                          {CodegenWarning{message, SourceLocation{1, 17}, 8},
                           CodegenWarning{message, SourceLocation{1, 9}, 17},
                           kStatementNotGenerated}});

    // A subquery that names no table is serialized with no FROM, as written.
    REQUIRE(generate("SELECT (SELECT 1) FROM users") == "auto rows = storage.select(select(1), from<Users>());");
    // And one with a FROM of its own reads its own table, the way the SQL does.
    REQUIRE(generate("SELECT (SELECT a FROM users) FROM users") ==
            "auto rows = storage.select(select(&Users::a), from<Users>());");
}

// A subquery over a FROM of its own is typed by that FROM, the way the emitter writes its columns.
// What decides is the FROM clause being written at all, not the sources in it being ones the
// schema answers for: a subquery reading a CTE names a scope of its own, whose column comes out
// `column<cte_0>(…)` and is typed by the SELECT the CTE was built from, so the outer table's
// same-named column answers nothing for it.
TEST_CASE("codegen: a subquery with a FROM of its own is typed by that FROM") {
    auto result = generateLastOfBatch("CREATE TABLE t(b TEXT, c REAL); SELECT (SELECT coalesce(b, c) FROM t) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(select(coalesce<std::string>(&T::b, &T::c))), from<T>());");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(a TEXT); WITH k(a) AS (SELECT 1) "
                                 "SELECT (SELECT coalesce(a, 1) FROM k) FROM t;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto k__a = colalias_a{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= k__a)), "
                           "select(as_optional(select(coalesce(column<cte_0>(k__a), 1))), from<T>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                 "namespace sqlite_orm::literals` scope for `_ctealias`"}});
}

// The same at the top level: a select with no FROM whose code names a table only through a
// subquery in it is given that table as its FROM, one row per row of it where SQLite answers a
// single one — and no row at all where the table is empty. A column the select names itself has
// no row to be read off there, which SQLite refuses (`no such column`), so that form is left to
// the FROM sqlite_orm infers, as before.
TEST_CASE("codegen: a top-level SELECT with no FROM that names a table through a subquery is not generated") {
    const std::string message =
        "a SELECT with no FROM that names a table is not mapped to sqlite_orm: a select(...) with no "
        "from<...>() gets a FROM of every table its code names, and there is no form of it that has none";

    REQUIRE(generateFull("SELECT (SELECT count(*) FROM users)") ==
            CodeGenResult{"/* SELECT without FROM */", {}, {CodegenWarning{message, SourceLocation{1, 1}, 35}}});
    // The placeholder explains no CAST of the result column it threw away: neither the one around
    // an EXISTS nor the one around a bitwise operator leaves a comment behind.
    REQUIRE(generateFull("SELECT EXISTS (SELECT 1 FROM users)") ==
            CodeGenResult{"/* SELECT without FROM */", {}, {CodegenWarning{message, SourceLocation{1, 1}, 35}}});
    const auto bitwise = generateFull("SELECT (SELECT count(*) FROM users) & 1");
    REQUIRE(bitwise.code == "/* SELECT without FROM */");
    REQUIRE(bitwise.warnings == std::vector<CodegenWarning>{CodegenWarning{message, SourceLocation{1, 1}, 39}});
    REQUIRE(bitwise.comments.empty());
    // The placeholder carries the decision points the select made on the way, as every one does.
    const auto inWhere = generateFull("SELECT 1 WHERE 2 IN (SELECT a FROM users)");
    REQUIRE(inWhere.code == "/* SELECT without FROM */");
    REQUIRE(inWhere.warnings == std::vector<CodegenWarning>{CodegenWarning{message, SourceLocation{1, 1}, 41}});
    // A compound arm, an INSERT ... SELECT and a view body are selects of the same kind.
    REQUIRE(generateFull("SELECT 1 UNION SELECT (SELECT count(*) FROM users)") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 16}, 35}, kStatementNotGenerated}});
    REQUIRE(generateFull("INSERT INTO users SELECT (SELECT count(*) FROM users)") ==
            CodeGenResult{{}, {}, {CodegenWarning{message, SourceLocation{1, 19}, 35}, kStatementNotGenerated}});

    // Nothing named, nothing inferred.
    REQUIRE(generate("SELECT (SELECT 1)") == "auto rows = storage.select(select(1));");
}

// The numbers a value is read back as form a lattice rather than a line: `bool` under `int`, `int`
// under both `int64_t` and `double`, and `int64_t` and `double` beside each other with nothing
// above them — a double loses every integer past 2^53 and an int64_t the fractional part of a
// REAL. Reducing that pair to a `double` would swap a call that does not compile for one that
// silently rounds, so it goes to the text fallback and reports it. The fold over a call's
// arguments is total and order-free, so the same multiset of arguments answers the same however
// it is written.
TEST_CASE("codegen: the number a call is read back as reduces over a lattice, not a line") {
    auto result = generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL, f BOOLEAN);\n"
                                      "SELECT coalesce(r, i, NULL) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(&T::r, &T::i, nullptr)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<double>` next to a column typed "
            "`std::optional<int64_t>` has none, so the call is generated as `coalesce<std::string>(…)` — a number "
            "comes back as its digits. Spell the result type the call answers with where it is known");

    // The same three arguments in another order, which has to answer the same type.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL, f BOOLEAN);\n"
                                 "SELECT coalesce(NULL, i, r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(nullptr, &T::i, &T::r)));");
    REQUIRE(result.warnings.size() == 1);

    // A `bool` and an `int` are both carried by an `int`, and an `int` by a `double` exactly, so
    // those pairs keep their number and report nothing.
    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL, f BOOLEAN);\n"
                                 "SELECT coalesce(NULL, f, 1) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int>(nullptr, &T::f, 1));");
    REQUIRE(result.warnings.empty());

    result = generateLastOfBatch("CREATE TABLE t(i INTEGER, r REAL, f BOOLEAN);\n"
                                 "SELECT coalesce(NULL, 1, r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<double>(nullptr, 1, &T::r));");
    REQUIRE(result.warnings.empty());
}

// A built-in answers NULL over arguments that hold none far more often than it merely propagates
// one, so a call is ruled nullable unless the function is known to answer NULL for no reason other
// than a NULL argument. Every expression here is NULL in libsqlite3 3.45.1, the version this
// project links, over arguments the SQL spells out; the math ones need that library rather than the
// `sqlite3` CLI in the image, which is built without the math functions. Read back in "runtime: a
// built-in that answers NULL over spelled-out arguments reads the NULL back".
TEST_CASE("codegen: a call of a built-in SQLite answers NULL for over spelled-out arguments is widened") {
    REQUIRE(generate("SELECT nullif(1, 1) + 1;") == "auto rows = storage.select(as_optional(nullif(1, 1) + 1));");
    REQUIRE(generate("SELECT date('bogus');") == "auto rows = storage.select(as_optional(date(\"bogus\")));");
    REQUIRE(generate("SELECT date('bogus') || 'x';") ==
            "auto rows = storage.select(as_optional(c(date(\"bogus\")) || \"x\"));");
    REQUIRE(generate("SELECT julianday('bogus');") == "auto rows = storage.select(as_optional(julianday(\"bogus\")));");
    REQUIRE(generate("SELECT strftime('%Y', 'bogus');") ==
            "auto rows = storage.select(as_optional(sqlite_orm::strftime(\"%Y\", \"bogus\")));");
    REQUIRE(generate("SELECT unicode('');") == "auto rows = storage.select(as_optional(unicode(\"\")));");
    REQUIRE(generate("SELECT unicode('') + 1;") == "auto rows = storage.select(as_optional(unicode(\"\") + 1));");
    REQUIRE(generate("SELECT sign('abc');") == "auto rows = storage.select(as_optional(sign(\"abc\")));");
    REQUIRE(generate("SELECT json_extract('{}', '$.a');") ==
            "auto rows = storage.select(as_optional(json_extract<std::string>(\"{}\", \"$.a\")));");
    REQUIRE(generate("SELECT sqrt(-1);") == "auto rows = storage.select(as_optional(sqlite_orm::sqrt(-1)));");
    // `substr(x'', 1)` is NULL rather than an empty blob, and `printf('')` NULL rather than an
    // empty string, so neither is a function that only propagates a NULL argument.
    REQUIRE(generate("SELECT substr('abc', 1, 1);") ==
            "auto rows = storage.select(as_optional(substr(\"abc\", 1, 1)));");
    REQUIRE(generate("SELECT printf('') || 'x';") ==
            "auto rows = storage.select(as_optional(c(sqlite_orm::printf(\"\")) || \"x\"));");
    // An aggregate is NULL over an empty rowset whatever its argument holds. `sum`, `max` and `min`
    // are left plain as a result column — sqlite_orm declares them `std::unique_ptr` — but an
    // operator over one is typed by the operator alone and has to carry the NULL itself.
    REQUIRE(generate("SELECT sum(1) + 1;") == "auto rows = storage.select(as_optional(sum(1) + 1));");
    REQUIRE(generate("SELECT avg(1) + 1;") == "auto rows = storage.select(as_optional(avg(1) + 1));");
}

// SQLite 3.48 added `iif(X, Y)` as a spelling of `iif(X, Y, NULL)`, so the short form answers NULL
// whenever X is false whatever its arguments hold — `SELECT iif(0, 1)` is NULL in sqlite3 3.51 —
// and only the three-argument form propagates a NULL argument and nothing else. The nullability
// rule is written over the arity for that reason; what a short form generates is now the
// expressibility gate's answer, because sqlite_orm declares the three-argument `iif` alone
// (pinned in "codegen: a built-in written with an argument count sqlite_orm has no overload for is
// not generated").
TEST_CASE("codegen: an iif in its three-argument form is not widened") {
    REQUIRE(generate("SELECT iif(0, 1, 2);") == "auto rows = storage.select(iif(0, 1, 2));");
    REQUIRE(generate("SELECT iif(0, 1, 2) + 1;") == "auto rows = storage.select(iif(0, 1, 2) + 1);");
}

// The widening stops where SQLite never answers NULL and where sqlite_orm reports a nullable type
// already. Checked against sqlite3 3.51 over a NULL argument: `hex(NULL)` is the empty text,
// `quote(NULL)` the text 'NULL', `count(NULL)` 0, `total(NULL)` 0.0, `iif(NULL, 1, 2)` 2 and
// `NULL IN ()` 0, and a predicate, a CAST or a function call over operands the SQL spells out has
// no NULL to report either, as long as the function answers NULL for no reason other than a NULL
// argument — `abs`, `instr`, `length`, `round`, `upper` and the rest of the list in
// `sqliteFunctionOnlyPropagatesANullArgument`. `abs`, `max`, `min` and `sum` are declared
// `std::unique_ptr` in sqlite_orm and `coalesce`, `ifnull`, `nullif`, `iif`, `likely`, `unlikely`
// and `likelihood` as the result of an argument, so widening one of those would nest a second
// nullable around the first — unless that argument is typed without a NULL: `length` is typed `int`
// however NULL the row is, so `iif(1, length(a), 2)` and `likely(length(a))` are typed `int` too and
// are widened, while `likely(a)` over a column is typed nullably already. `row_number` and the
// other ranks are never NULL, and a `lag` over a column no schema declares is typed as whatever
// field the caller declares for it, which this layer does not know — the window widening is
// pinned over a schema in "codegen: a window value function over an argument typed without a NULL
// is generated as as_optional". A MATCH has no widening either: SQLite refuses `a MATCH 'x'` as a
// result column outside an FTS table, and sqlite_orm has no result type for `match_t`.
// A user-defined function is left alone too — it is called through the generated struct's
// `operator()`, and the row carries back the type that operator declares — which
// "codegen: an argument under a dropped COLLATE keeps its name and type" spells out in full.
TEST_CASE("codegen: a predicate, a CAST or a function call that cannot be NULL keeps the type sqlite_orm gives it") {
    REQUIRE(generate("SELECT 1 BETWEEN 2 AND 3;") == "auto rows = storage.select(between(1, 2, 3));");
    REQUIRE(generate("SELECT a IN () FROM users;") ==
            "auto rows = storage.select(in(&Users::a, std::vector<int64_t>{}));");
    REQUIRE(generate("SELECT a NOT IN () FROM users;") ==
            "auto rows = storage.select(not_in(&Users::a, std::vector<int64_t>{}));");
    REQUIRE(generate("SELECT CAST(1 AS TEXT);") == "auto rows = storage.select(cast<std::string>(1));");
    REQUIRE(generate("SELECT length('x');") == "auto rows = storage.select(length(\"x\"));");
    REQUIRE(generate("SELECT upper('a') || 'x';") == "auto rows = storage.select(c(upper(\"a\")) || \"x\");");
    REQUIRE(generate("SELECT instr('abc', 'b');") == "auto rows = storage.select(instr(\"abc\", \"b\"));");
    REQUIRE(generate("SELECT json_valid('{}');") == "auto rows = storage.select(json_valid(\"{}\"));");
    REQUIRE(generate("SELECT round(1.5);") == "auto rows = storage.select(sqlite_orm::round(1.5));");
    REQUIRE(generate("SELECT pi();") == "auto rows = storage.select(pi());");
    REQUIRE(generate("SELECT hex(a) FROM users;") == "auto rows = storage.select(hex(&Users::a));");
    REQUIRE(generate("SELECT quote(a) FROM users;") == "auto rows = storage.select(quote(&Users::a));");
    REQUIRE(generate("SELECT soundex(a) FROM users;") == "auto rows = storage.select(soundex(&Users::a));");
    REQUIRE(generate("SELECT count(a) FROM users;") == "auto rows = storage.select(count(&Users::a));");
    REQUIRE(generate("SELECT total(a) FROM users;") == "auto rows = storage.select(total(&Users::a));");
    REQUIRE(generate("SELECT abs(a) FROM users;") == "auto rows = storage.select(sqlite_orm::abs(&Users::a));");
    REQUIRE(generate("SELECT max(a) FROM users;") == "auto rows = storage.select(max(&Users::a));");
    REQUIRE(generate("SELECT sum(a) FROM users;") == "auto rows = storage.select(sum(&Users::a));");
    REQUIRE(generate("SELECT coalesce(a, 1) FROM users;") == "auto rows = storage.select(coalesce(&Users::a, 1));");
    REQUIRE(generate("SELECT iif(a, 1, 2) FROM users;") == "auto rows = storage.select(iif(&Users::a, 1, 2));");
    REQUIRE(generate("SELECT iif(1, length(a), 2) FROM users;") ==
            "auto rows = storage.select(as_optional(iif(1, length(&Users::a), 2)));");
    REQUIRE(generate("SELECT likely(length(a)) FROM users;") ==
            "auto rows = storage.select(as_optional(likely(length(&Users::a))));");
    REQUIRE(generate("SELECT likely(a) FROM users;") == "auto rows = storage.select(likely(&Users::a));");
    REQUIRE(generate("SELECT lag(a) OVER () FROM users;") == "auto rows = storage.select(lag(&Users::a).over());");
    REQUIRE(generate("SELECT lag(a) OVER (ORDER BY a) FROM users;") ==
            "auto rows = storage.select(lag(&Users::a).over(order_by(&Users::a)));");
    REQUIRE(generate("SELECT row_number() OVER () FROM users;") ==
            "auto rows = storage.select(row_number().over(), from<Users>());");
    REQUIRE(generate("SELECT a MATCH 'x' FROM users;") ==
            "auto rows = storage.select(match(&Users::a, \"x\"), from<Users>());");
    REQUIRE(generate("SELECT count(*) FROM users;") == "auto rows = storage.select(count<Users>());");
}

// sqlite_orm types `lag`, `lead`, `first_value`, `last_value` and `nth_value` as their value argument,
// so only an argument typed nullably carries a NULL through. Over a NOT NULL column, a constant or an
// operator the argument is typed without one, while the window answers NULL on its own: checked
// against sqlite3 3.51 over `t(b INTEGER NOT NULL, a INTEGER)` holding (1, NULL), (2, 5), (3, NULL),
// `lag(b) OVER (ORDER BY b)` is NULL on the first row and `lead(b)` on the last, `lag(b, 1, a)`
// answers its NULL default there, `first_value` and `last_value` are NULL over an empty frame — one
// spelled out, or a named window that may carry one — and `nth_value(b, 2)` over a frame of one row.
// An aggregate run as a window is widened by the rule a plain call is: `avg` and `group_concat` are
// NULL over an empty frame. Values read back in "runtime: a window function over a NOT NULL column
// reads the NULL back".
TEST_CASE("codegen: a window value function over an argument typed without a NULL is generated as as_optional") {
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(b) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(as_optional(lag(&T::b).over(order_by(&T::b))));");
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lead(b) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(as_optional(lead(&T::b).over(order_by(&T::b))));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(b + 1) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(as_optional(lag(c(&T::b) + 1).over(order_by(&T::b))));");
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(1) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(as_optional(lag(1).over(order_by(&T::b))));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(b, 1, a) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(as_optional(lag(&T::b, 1, &T::a).over(order_by(&T::b))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT first_value(b) OVER (ORDER BY b "
                                "ROWS BETWEEN 2 PRECEDING AND 1 PRECEDING) FROM t;")
                .code == "auto rows = storage.select(as_optional(first_value(&T::b).over(order_by(&T::b), "
                         "sqlite_orm::rows(preceding(2), preceding(1)))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT last_value(b) OVER (ORDER BY b "
                                "ROWS CURRENT ROW EXCLUDE CURRENT ROW) FROM t;")
                .code == "auto rows = storage.select(as_optional(last_value(&T::b).over(order_by(&T::b), "
                         "sqlite_orm::rows(current_row(), current_row()).exclude_current_row())));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT first_value(b) OVER w FROM t "
                                "WINDOW w AS (ORDER BY b);")
                .code == "auto rows = storage.select(as_optional(first_value(&T::b).over(window_ref(\"w\"))), "
                         "window(\"w\", order_by(&T::b)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT nth_value(b, 2) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(as_optional(nth_value(&T::b, 2).over(order_by(&T::b))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT avg(b) OVER (ORDER BY b ROWS "
                                "BETWEEN 2 PRECEDING AND 1 PRECEDING) FROM t;")
                .code == "auto rows = storage.select(as_optional(avg(&T::b).over(order_by(&T::b), "
                         "sqlite_orm::rows(preceding(2), preceding(1)))));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT group_concat(b) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(as_optional(group_concat(&T::b).over(order_by(&T::b))));");
}

// The counter-checks, against the same sqlite3 3.51 table: a nullable column argument is typed
// `std::optional` by sqlite_orm already and `abs` `std::unique_ptr`, so widening either would nest a
// second nullable around the first; `lag(b, 1, 0)` answers its default 0 where no row is reached;
// the default frame always holds the current row, so `first_value(b)`, `last_value(b)` and
// `nth_value(b, 1)` over it answer a value of `b`; the ranks are never NULL, `sum` is typed
// `std::unique_ptr` and `count` is never NULL.
TEST_CASE("codegen: a window function that cannot answer NULL or is typed nullably keeps its type") {
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(a) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(lag(&T::a).over(order_by(&T::b)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(abs(b)) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(lag(sqlite_orm::abs(&T::b)).over(order_by(&T::b)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT lag(b, 1, 0) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(lag(&T::b, 1, 0).over(order_by(&T::b)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT first_value(b) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(first_value(&T::b).over(order_by(&T::b)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT last_value(b) OVER (PARTITION BY a) FROM t;")
                .code == "auto rows = storage.select(last_value(&T::b).over(partition_by(&T::a)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT nth_value(b, 1) OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(nth_value(&T::b, 1).over(order_by(&T::b)));");
    REQUIRE(generateLastOfBatch(
                "CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT row_number() OVER (ORDER BY b) FROM t;")
                .code == "auto rows = storage.select(row_number().over(order_by(&T::b)));");
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT ntile(2) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(ntile(2).over(order_by(&T::b)));");
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT sum(b) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(sum(&T::b).over(order_by(&T::b)));");
    REQUIRE(
        generateLastOfBatch("CREATE TABLE t(b INTEGER NOT NULL, a INTEGER); SELECT count(b) OVER (ORDER BY b) FROM t;")
            .code == "auto rows = storage.select(count(&T::b).over(order_by(&T::b)));");
}

// sqlite_orm types `case_t<R, …>` as R, and R is the type inferred for the first branch's result —
// `int` for a branch holding a NULL — so a CASE that answers NULL reached the caller as 0. SQLite
// answers a CASE with the result of the branch it takes, with the ELSE result where no branch
// matches, and with a NULL where none matches and no ELSE is written: `SELECT typeof(CASE WHEN 1
// THEN NULL ELSE 0 END)` and `SELECT typeof(CASE WHEN 0 THEN 1 END)` are both null in sqlite3 3.51.
// The inference that picks R never names a nullable type, so there is no `case_` already widened.
// Values checked in "runtime: a CASE result column that can be NULL reads the NULL back".
TEST_CASE("codegen: a CASE result column that can be NULL is generated as as_optional") {
    REQUIRE(generate("SELECT CASE WHEN 1 THEN NULL ELSE 0 END;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(1, then(nullptr)).else_(0).end()));");
    REQUIRE(generate("SELECT CASE WHEN 1 THEN NULL END;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(1, then(nullptr)).end()));");
    REQUIRE(generate("SELECT CASE WHEN 0 THEN 1 ELSE NULL END;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(0, then(1)).else_(nullptr).end()));");
    // No ELSE: the CASE answers NULL for every row no branch matches, whatever the branches hold.
    REQUIRE(generate("SELECT CASE WHEN 0 THEN 1 END;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(0, then(1)).end()));");
    REQUIRE(generate("SELECT CASE a WHEN 1 THEN 2 END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<int>(&Users::a).when(1, then(2)).end()));");
    // A branch that always matches leaves no row for the missing ELSE — `SELECT CASE WHEN 1 THEN 2
    // END` is 2 in sqlite3 3.51, never NULL — and it is widened all the same: telling those apart
    // means evaluating what SQLite makes of the condition, and an answer of `always` that is wrong
    // reads a NULL back as 0 again, while one widened for nothing only carries an `std::optional`
    // that is always engaged.
    REQUIRE(generate("SELECT CASE WHEN 1 THEN 2 END;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(1, then(2)).end()));");
    // A branch other than the first is asked as well, and so is a result that is not a NULL
    // literal: a nullable column, and a division SQLite answers with NULL rather than an error.
    REQUIRE(generate("SELECT CASE WHEN 0 THEN 1 WHEN 1 THEN a ELSE 2 END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(0, then(1)).when(1, "
            "then(&Users::a)).else_(2).end()));");
    REQUIRE(generate("SELECT CASE WHEN 1 THEN 1 / 0 ELSE 2 END;") ==
            "auto rows = storage.select(as_optional(case_<int64_t>().when(1, then(c(1) / 0)).else_(2).end()));");
    // The CASE under a dropped COLLATE is the node the result column comes out as, so it is the
    // one the widening is decided from, the way it is for an operator.
    REQUIRE(generate("SELECT (CASE WHEN 1 THEN NULL ELSE 0 END) COLLATE BINARY;") ==
            "auto rows = storage.select(as_optional(case_<int>().when(1, then(nullptr)).else_(0).end()));");
}

// The operand a simple CASE compares and the conditions of a searched one pick the branch rather
// than fill it, so a NULL among them takes no branch and leaves the value to the ELSE:
// `SELECT CASE NULL WHEN 1 THEN 2 ELSE 3 END` and `SELECT CASE WHEN NULL THEN 2 ELSE 3 END` are
// both 3 in sqlite3 3.51, and `CASE WHEN a THEN 'x' ELSE 'y' END` over a NULL `a` is 'y'. With an
// ELSE written and no result that can be NULL, `case_<R>` carries every value the CASE answers.
TEST_CASE("codegen: a CASE result column that cannot be NULL keeps the type sqlite_orm gives it") {
    REQUIRE(generate("SELECT CASE WHEN 1 THEN 2 ELSE 3 END;") ==
            "auto rows = storage.select(case_<int>().when(1, then(2)).else_(3).end());");
    REQUIRE(generate("SELECT CASE NULL WHEN 1 THEN 2 ELSE 3 END;") ==
            "auto rows = storage.select(case_<int>(nullptr).when(1, then(2)).else_(3).end());");
    REQUIRE(generate("SELECT CASE WHEN NULL THEN 2 ELSE 3 END;") ==
            "auto rows = storage.select(case_<int>().when(nullptr, then(2)).else_(3).end());");
    REQUIRE(generate("SELECT CASE a WHEN 1 THEN 2 ELSE 3 END FROM users;") ==
            "auto rows = storage.select(case_<int>(&Users::a).when(1, then(2)).else_(3).end());");
    REQUIRE(generate("SELECT CASE WHEN a THEN 'x' ELSE 'y' END FROM users;") ==
            "auto rows = storage.select(case_<std::string>().when(&Users::a, then(\"x\")).else_(\"y\").end());");
    // The same answer is given for a CASE standing as an argument: `length` only propagates a NULL
    // its argument holds, and this CASE holds none, so the call is not widened either.
    REQUIRE(
        generate("SELECT length(CASE WHEN a THEN 'x' ELSE 'y' END) FROM users;") ==
        "auto rows = storage.select(length(case_<std::string>().when(&Users::a, then(\"x\")).else_(\"y\").end()));");
}

// A branch naming a schema column is read back as the field of that column, and `case_<R>` has to
// hold it: taken for the default `int` a reference answers with when nothing is known, a TEXT
// column came out `case_<int>`, which compiles and reads every TEXT value back as 0, and no
// warning said so. The column is folded in wherever it stands — a WHEN branch or the ELSE —
// and a NULL beside it adds nothing but the `as_optional`. Every select below was compiled and run
// against sqlite3 3.51 over the schema written here: a column past the int32 range, a REAL, and
// the text an INTEGER beside a REAL is read through all come back as sqlite3 prints them.
TEST_CASE("codegen: a CASE branch naming a column is read through the column's type") {
    const std::string_view schema = "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL, email TEXT, "
                                    "age INTEGER, score REAL, data BLOB);\n";
    const auto generateOverSchema = [&schema](std::string_view select) {
        return generateLastOfBatch(std::string(schema) + std::string(select)).code;
    };
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN name ELSE 'x' END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(&Users::name)).else_(\"x\").end()));");
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN email ELSE NULL END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(&Users::email)).else_(nullptr).end()));");
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN 'a' ELSE name END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(\"a\")).else_(&Users::name).end()));");
    // No branch spells a type out as a literal, so only the columns can say what `R` is.
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN name ELSE age END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(&Users::name)).else_(&Users::age).end()));");
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN NULL ELSE email END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(nullptr)).else_(&Users::email).end()));");
    // An INTEGER column is an `int64_t` field, so a branch naming one is not read through an `int`
    // that would cut every value past 2^31.
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN age ELSE 0 END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<int64_t>().when(c(&Users::age) > 1, "
            "then(&Users::age)).else_(0).end()));");
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN 0 ELSE users.age END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<int64_t>().when(c(&Users::age) > 1, "
            "then(0)).else_(&Users::age).end()));");
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN score ELSE 0 END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<double>().when(c(&Users::age) > 1, "
            "then(&Users::score)).else_(0).end()));");
    // An INTEGER column beside a REAL one is the pair with no number over it, the same as a
    // literal of each.
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN age ELSE score END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(&Users::age)).else_(&Users::score).end()));");
    // A BLOB column beside anything else is read through the `std::vector<char>` that keeps every
    // byte of it; an `std::string` would stop at the first NUL.
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN data ELSE name END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::vector<char>>().when(c(&Users::age) > 1, "
            "then(&Users::data)).else_(&Users::name).end()));");
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN x'00' ELSE name END FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::vector<char>>().when(c(&Users::age) > 1, "
            "then(std::vector<char>{'\\x00'})).else_(&Users::name).end()));");
    // A CASE nested in a branch answers with the columns of its own branches too.
    REQUIRE(generateOverSchema("SELECT CASE WHEN age > 1 THEN CASE WHEN age > 2 THEN name END ELSE NULL END "
                               "FROM users;") ==
            "auto rows = storage.select(as_optional(case_<std::string>().when(c(&Users::age) > 1, "
            "then(case_<std::string>().when(c(&Users::age) > 2, then(&Users::name)).end())).else_(nullptr)"
            ".end()));");
}

// A WHERE or an ORDER BY is not read back, so the expression generator stays as it was: only the
// result column of a select is widened.
TEST_CASE("codegen: as_optional is confined to the result columns of a select") {
    REQUIRE(generate("SELECT * FROM users WHERE a + 1 > 2;") ==
            "auto rows = storage.get_all<Users>(where(c(&Users::a) + 1 > 2));");
    REQUIRE(generate("SELECT id FROM users ORDER BY a + 1;") ==
            "auto rows = storage.select(&Users::id, order_by(c(&Users::a) + 1));");
    REQUIRE(generate("a + 1") == "c(&User::a) + 1");
}

TEST_CASE("codegen: as_optional reaches every form a result column is generated in") {
    REQUIRE(generate("SELECT a + 1 AS total FROM users;") ==
            "struct TotalAlias : sqlite_orm::alias_tag {\n"
            "    static const std::string& get() {\n"
            "        static const std::string res = \"total\";\n"
            "        return res;\n"
            "    }\n"
            "};\n"
            "auto rows = storage.select(as<TotalAlias>(as_optional(c(&Users::a) + 1)));");
    REQUIRE(generate("SELECT DISTINCT a + 1 FROM users;") ==
            "auto rows = storage.select(distinct(as_optional(c(&Users::a) + 1)));");
    REQUIRE(generate("SELECT a + 1, a * 2 FROM users;") ==
            "auto rows = storage.select(columns(as_optional(c(&Users::a) + 1), "
            "as_optional(c(&Users::a) * 2)));");
    REQUIRE(generate("SELECT DISTINCT a + 1, a * 2 FROM users;") ==
            "auto rows = storage.select(distinct(columns(as_optional(c(&Users::a) + 1), "
            "as_optional(c(&Users::a) * 2))));");
}

// sqlite_orm types `&`, `|`, `<<`, `>>` and `~` as `int`, so the int64 SQLite computes reached the
// caller truncated: `9223372036854775807 & -1` came back as -1. SQLite answers a bitwise operator
// with an INTEGER or a NULL whatever its operands hold — checked over 1463 operand pairs against
// sqlite3 3.51, none of them REAL or TEXT — and a CAST to INTEGER keeps both, `typeof` included,
// so the CAST only widens the C++ type. Values checked in "runtime: a bitwise result column reads
// the whole int64 back".
TEST_CASE("codegen: a bitwise result column is cast to an int64_t") {
    REQUIRE(generate("SELECT a & -1 FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(c(&Users::a) & -1)));");
    REQUIRE(generate("SELECT a | 0 FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(c(&Users::a) | 0)));");
    REQUIRE(generate("SELECT a << 1 FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(c(&Users::a) << 1)));");
    REQUIRE(generate("SELECT a >> 1 FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(c(&Users::a) >> 1)));");
    REQUIRE(generate("SELECT ~a FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(~c(&Users::a))));");
    // A unary plus generates its operand's code, so the operand is what carries the CAST.
    REQUIRE(generate("SELECT +(a & -1) FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(c(&Users::a) & -1)));");
    // An operator over literals alone needs no `as_optional`, and still needs the CAST.
    REQUIRE(generate("SELECT 9223372036854775807 & -1;") ==
            "auto rows = storage.select(cast<int64_t>(c(9223372036854775807) & -1));");
    // Only the top-level operator of a result column decides the type the row is read back with.
    REQUIRE(generate("SELECT (a & -1) + 1 FROM users;") ==
            "auto rows = storage.select(as_optional((c(&Users::a) & -1) + 1));");
}

// sqlite_orm declares no result type for `exists_t`, so `select(exists(…))` did not compile while
// codegen reported nothing (card 482). Every other predicate it has, `not exists(…)` included, is
// typed `bool`, and so is the CAST the column is generated with: SQLite answers EXISTS with the
// INTEGER 0 or 1, and `CAST(… AS INTEGER)` — what sqlite_orm writes for a `bool` — keeps both,
// `typeof` included (checked against sqlite3 3.51). Values checked in "runtime: an EXISTS result
// column reads back the 0 or 1 SQLite answers".
TEST_CASE("codegen: an EXISTS result column is cast to a bool") {
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(&Orders::b))), from<Users>());");
    REQUIRE(generate("SELECT a, EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(columns(&Users::a, cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    REQUIRE(generate("SELECT DISTINCT EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(distinct(cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    // A unary plus generates its operand's code, so the operand is what carries the CAST.
    REQUIRE(generate("SELECT +EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(&Orders::b))), from<Users>());");
    // `not exists(…)` is a `negated_condition_t`, which sqlite_orm types `bool` already.
    REQUIRE(generate("SELECT NOT EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(not (exists(select(&Orders::b))), from<Users>());");
    // Nothing reads a WHERE back, so the EXISTS there stays the condition it is.
    REQUIRE(generate("SELECT a FROM users WHERE EXISTS (SELECT b FROM orders);") ==
            "auto rows = storage.select(&Users::a, from<Users>(), where(exists(select(&Orders::b))));");
}

// A select read anywhere else has no row type over a bare `exists_t` either: a compound arm, the
// select of an IN, the body of a CTE. The CAST is no widening a caller decides — without it the
// statement does not compile — so every such column carries it, whatever stands beside it.
TEST_CASE("codegen: an EXISTS result column of a nested select is cast to a bool") {
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) FROM users UNION SELECT a FROM users;") ==
            "auto rows = storage.select(union_(select(cast<bool>(exists(select(&Orders::b))), from<Users>()), "
            "select(&Users::a)));");
    REQUIRE(generate("SELECT a FROM users WHERE a IN (SELECT EXISTS (SELECT b FROM orders) FROM users);") ==
            "auto rows = storage.select(&Users::a, from<Users>(), "
            "where(in(&Users::a, select(cast<bool>(exists(select(&Orders::b))), from<Users>()))));");
}

// sqlite_orm declares the arithmetic, the ordering comparisons and the bit operators only where an
// operand is an arithmetic operand or an operator argument, and `exists_t` is neither, so
// `exists(…) + 1` did not compile while codegen reported nothing (card 614). The EXISTS operand is
// generated as `cast<bool>(exists(…))` wherever the expression stands — a result column, a WHERE,
// an ORDER BY — and on either side. Values checked in "runtime: an EXISTS under an operator reads
// back the value SQLite answers".
TEST_CASE("codegen: an EXISTS under an arithmetic, ordering or bit operator is cast to a bool") {
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) + 1 FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(&Orders::b))) + 1, from<Users>());");
    REQUIRE(generate("SELECT 1 + EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(c(1) + cast<bool>(exists(select(&Orders::b))), from<Users>());");
    REQUIRE(generate("SELECT a * EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(as_optional(c(&Users::a) * cast<bool>(exists(select(&Orders::b)))), "
            "from<Users>());");
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) < a FROM users;") ==
            "auto rows = storage.select(as_optional(cast<bool>(exists(select(&Orders::b))) < &Users::a), "
            "from<Users>());");
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) & 1 FROM users;") ==
            "auto rows = storage.select(cast<int64_t>(cast<bool>(exists(select(&Orders::b))) & 1), from<Users>());");
    REQUIRE(generate("SELECT ~EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select(cast<int64_t>(~cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    // A unary plus generates its operand's code, so the operand is what carries the CAST.
    REQUIRE(generate("SELECT +EXISTS (SELECT b FROM orders) + 1 FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(&Orders::b))) + 1, from<Users>());");
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) + EXISTS (SELECT c FROM orders) FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(&Orders::b))) + "
            "cast<bool>(exists(select(&Orders::c))), from<Users>());");
    REQUIRE(generate("SELECT a FROM users WHERE EXISTS (SELECT b FROM orders) + a > 1;") ==
            "auto rows = storage.select(&Users::a, from<Users>(), "
            "where(cast<bool>(exists(select(&Orders::b))) + &Users::a > 1));");
    // `==`, `!=` and `&&` are declared for a condition, and a unary minus is generated as a
    // subtraction from `c(0)`, an operator argument already: those keep the bare EXISTS.
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) = 1 FROM users;") ==
            "auto rows = storage.select(exists(select(&Orders::b)) == 1, from<Users>());");
    REQUIRE(generate("SELECT EXISTS (SELECT b FROM orders) AND a FROM users;") ==
            "auto rows = storage.select(as_optional(exists(select(&Orders::b)) and &Users::a), from<Users>());");
    REQUIRE(generate("SELECT -EXISTS (SELECT b FROM orders) FROM users;") ==
            "auto rows = storage.select((c(0) - (exists(select(&Orders::b)))), from<Users>());");
}

TEST_CASE("codegen: an EXISTS under an operator carries its comment") {
    const std::string comment =
        "An EXISTS under an arithmetic, ordering or bit operator is generated as "
        "`cast<bool>(exists(…))`: sqlite_orm declares those operators only where an operand is an "
        "arithmetic operand or an operator argument, and `exists_t` is neither, so "
        "`exists(…) + 1` does not compile. SQLite answers EXISTS with the INTEGER 0 or 1, and the "
        "CAST to INTEGER sqlite_orm writes for a `bool` keeps both, typeof included.";
    REQUIRE(generateFull("SELECT EXISTS (SELECT b FROM orders) + 1 FROM users;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{1, 8}, 29}});
    // With both operands cast the comment is one, standing at the first.
    REQUIRE(generateFull("SELECT EXISTS (SELECT b FROM orders) + EXISTS (SELECT c FROM orders) FROM users;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{1, 8}, 29}});
    // In a WHERE no int64 widening of the `~` result column joins it.
    REQUIRE(generateFull("SELECT a FROM users WHERE ~EXISTS (SELECT b FROM orders);").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{1, 28}, 29}});
    REQUIRE(generateFull("SELECT EXISTS (SELECT b FROM orders) = 1 FROM users;").comments.empty());
}

// sqlite_orm deduces the result type of COALESCE, IFNULL, NULLIF, IIF, MAX, MIN, LIKELY, UNLIKELY
// and LIKELIHOOD from some of their arguments, and `exists_t` has no result type, so
// `coalesce(exists(…), 2)` did not compile while codegen reported nothing (card 623). An EXISTS in
// such a position is generated as `cast<bool>(exists(…))`. Values checked in "runtime: an EXISTS
// argument of a function typed by its arguments reads back the value SQLite answers".
TEST_CASE("codegen: an EXISTS argument a function is typed by is cast to a bool") {
    REQUIRE(generate("SELECT coalesce(EXISTS (SELECT b FROM orders), 2) FROM users;") ==
            "auto rows = storage.select(coalesce(cast<bool>(exists(select(&Orders::b))), 2), from<Users>());");
    REQUIRE(generate("SELECT coalesce(a, EXISTS (SELECT b FROM orders), 2) FROM users;") ==
            "auto rows = storage.select(coalesce(&Users::a, cast<bool>(exists(select(&Orders::b))), 2), "
            "from<Users>());");
    REQUIRE(generate("SELECT ifnull(EXISTS (SELECT b FROM orders), EXISTS (SELECT c FROM orders)) FROM users;") ==
            "auto rows = storage.select(ifnull(cast<bool>(exists(select(&Orders::b))), "
            "cast<bool>(exists(select(&Orders::c)))), from<Users>());");
    REQUIRE(generate("SELECT nullif(a, EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(nullif(&Users::a, cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    REQUIRE(generate("SELECT iif(a, 1, EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(iif(&Users::a, 1, cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    REQUIRE(generate("SELECT max(EXISTS (SELECT b FROM orders), 2) FROM users;") ==
            "auto rows = storage.select(max(cast<int64_t>(exists(select(&Orders::b))), 2), from<Users>());");
    REQUIRE(generate("SELECT max(EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(max(cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    REQUIRE(generate("SELECT unlikely(EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(unlikely(cast<bool>(exists(select(&Orders::b)))), from<Users>());");
    REQUIRE(generate("SELECT likelihood(EXISTS (SELECT b FROM orders), 0.5) FROM users;") ==
            "auto rows = storage.select(likelihood(cast<bool>(exists(select(&Orders::b))), 0.5), from<Users>());");
    REQUIRE(generate("SELECT a FROM users WHERE coalesce(EXISTS (SELECT b FROM orders), 0);") ==
            "auto rows = storage.select(&Users::a, from<Users>(), "
            "where(coalesce(cast<bool>(exists(select(&Orders::b))), 0)));");
    // A call around a MAX over an EXISTS reads its type off the CAST.
    REQUIRE(generate("SELECT coalesce(max(EXISTS (SELECT b FROM orders), a), 1) FROM users;") ==
            "auto rows = storage.select(coalesce<int64_t>(max(cast<int64_t>(exists(select(&Orders::b))), "
            "&Users::a), 1), from<Users>());");
    REQUIRE(generate("SELECT coalesce(max(EXISTS (SELECT b FROM orders)), 2.5) FROM users;") ==
            "auto rows = storage.select(coalesce<double>(max(cast<bool>(exists(select(&Orders::b)))), "
            "2.5), from<Users>());");
    // Parentheses generate their operand's code, so the operand is what carries the CAST.
    REQUIRE(generate("SELECT coalesce((EXISTS (SELECT b FROM orders)), 2) FROM users;") ==
            "auto rows = storage.select(coalesce(cast<bool>(exists(select(&Orders::b))), 2), from<Users>());");
    // An argument the result type is not read from keeps the bare EXISTS: the condition of an IIF,
    // the second argument of a scalar MIN, and the argument of a function declaring its own type.
    REQUIRE(generate("SELECT iif(EXISTS (SELECT b FROM orders), 1, 2) FROM users;") ==
            "auto rows = storage.select(iif(exists(select(&Orders::b)), 1, 2), from<Users>());");
    REQUIRE(generate("SELECT min(a, EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(min(&Users::a, exists(select(&Orders::b))), from<Users>());");
    REQUIRE(generate("SELECT sum(EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(sum(exists(select(&Orders::b))), from<Users>());");
    REQUIRE(generate("SELECT typeof(EXISTS (SELECT b FROM orders)) FROM users;") ==
            "auto rows = storage.select(typeof_(exists(select(&Orders::b))), from<Users>());");
    // A NOT EXISTS is a `negated_condition_t`, which is typed `bool` already.
    REQUIRE(generate("SELECT coalesce(NOT EXISTS (SELECT b FROM orders), 2) FROM users;") ==
            "auto rows = storage.select(coalesce(not (exists(select(&Orders::b))), 2), from<Users>());");
}

// sqlite_orm types a scalar MAX or MIN by its first argument alone, so `max(c(&Users::a) > 1,
// &Users::a)` read 2 and 3 back as `true` and `max(1, 2.5)` read 2.5 back as 2 (card 625). The first
// argument is cast to the common number of the arguments. Values checked in "runtime: a scalar max
// or min reads back the value SQLite answers whatever its first argument is typed".
TEST_CASE("codegen: the first argument of a scalar max or min is cast to the common number of its arguments") {
    REQUIRE(generate("SELECT max(1, 2.5);") == "auto rows = storage.select(max(cast<double>(1), 2.5));");
    REQUIRE(generate("SELECT min(a > 1, 2) FROM users;") ==
            "auto rows = storage.select(min(cast<int>(c(&Users::a) > 1), 2));");
    REQUIRE(generate("SELECT max(a > 1, 2, 0.5) FROM users;") ==
            "auto rows = storage.select(max(cast<double>(c(&Users::a) > 1), 2, 0.5));");
    // A condition widens to `int64_t` next to an argument whose type is not known: the CAST of 0,
    // 1 or NULL to INTEGER loses nothing.
    REQUIRE(generate("SELECT max(a > 1, a) FROM users;") ==
            "auto rows = storage.select(max(cast<int64_t>(c(&Users::a) > 1), &Users::a));");
    REQUIRE(generateLastOfBatch("CREATE TABLE users(a INTEGER, r REAL); SELECT min(a, r) FROM users;").code ==
            "auto rows = storage.select(min(cast<double>(&Users::a), &Users::r));");
    REQUIRE(generateLastOfBatch("CREATE TABLE users(a INTEGER, r REAL); SELECT max(a > 1, a) FROM users;").code ==
            "auto rows = storage.select(max(cast<int64_t>(c(&Users::a) > 1), &Users::a));");
    REQUIRE(generate("SELECT max(EXISTS (SELECT b FROM orders), 2.5) FROM users;") ==
            "auto rows = storage.select(max(cast<double>(exists(select(&Orders::b))), 2.5), from<Users>());");
    // A call around reads its type off the CAST.
    REQUIRE(generate("SELECT coalesce(max(1, 2.5), 1);") ==
            "auto rows = storage.select(coalesce<double>(max(cast<double>(1), 2.5), 1));");
    // Nothing to widen: the first argument is the widest number already, the others carry none,
    // their type is not known next to a number, or the call is the aggregate.
    REQUIRE(generate("SELECT max(2.5, 1);") == "auto rows = storage.select(max(2.5, 1));");
    REQUIRE(generate("SELECT max(a > 1, a < 2) FROM users;") ==
            "auto rows = storage.select(max(c(&Users::a) > 1, c(&Users::a) < 2));");
    REQUIRE(generate("SELECT max(1, NULL);") == "auto rows = storage.select(max(1, nullptr));");
    REQUIRE(generate("SELECT min(1, a) FROM users;") == "auto rows = storage.select(min(1, &Users::a));");
    REQUIRE(generateLastOfBatch("CREATE TABLE users(a INTEGER, r REAL); SELECT max(r, a) FROM users;").code ==
            "auto rows = storage.select(max(&Users::r, &Users::a));");
    REQUIRE(generate("SELECT max(a > 1) FROM users;") == "auto rows = storage.select(max(c(&Users::a) > 1));");

    REQUIRE(generateFull("SELECT max(1, 2.5);").comments ==
            std::vector<CodegenComment>{CodegenComment{
                "The first argument of a scalar MAX or MIN is generated as `cast<T>(…)` with `T` the common type of "
                "the numbers its arguments carry: sqlite_orm types the call by its first argument alone, so "
                "`max(c(&T::a) > 1, &T::a)` read 2 back as `true` and `max(1, 2.5)` read 2.5 back as 2. The CAST "
                "keeps the value SQLite compares; a REAL it makes of an integer is read back as the same `double` "
                "either way.",
                SourceLocation{1, 12},
                1}});
}

// A text or a BLOB after a number in a scalar MAX comes back as a number, which a CAST cannot mend
// without changing what SQLite compares: `max(5, '10')` is '10', `max('5', '10')` is '5'. The result
// column reports it instead (card 625). A scalar MIN answers the number or NULL, never the text or
// the BLOB, so it reports nothing: `min(1.5, x'00')` is 1.5, `min(1, 'a')` is 1.
TEST_CASE("codegen: a text or a BLOB after a number in a scalar max warns in a result column") {
    REQUIRE(generateFull("SELECT max(1, 'a');").warnings ==
            std::vector<CodegenWarning>{
                {"result column computed with `max` comes back as a number where SQLite answers with its text "
                 "argument, a `const char*`: sqlite_orm types a scalar `max` by its first argument alone — an "
                 "`int` —, and SQLite orders a text above every number and a BLOB above both. Put the text argument "
                 "first or spell the arguments as one type",
                 SourceLocation{1, 8},
                 3}});
    REQUIRE(generateFull("SELECT max(1.5, x'00');").warnings ==
            std::vector<CodegenWarning>{
                {"result column computed with `max` comes back as a number where SQLite answers with its BLOB "
                 "argument, a `std::vector<char>`: sqlite_orm types a scalar `max` by its first argument alone — a "
                 "`double` —, and SQLite orders a text above every number and a BLOB above both. Put the BLOB "
                 "argument first or spell the arguments as one type",
                 SourceLocation{1, 8},
                 3}});
    REQUIRE(generateFull("SELECT min(1.5, x'00');").warnings.empty());
    REQUIRE(generateFull("SELECT min(1, 'a');").warnings.empty());
    // A text first reads a number back as its digits, and a WHERE hands the value to nobody.
    REQUIRE(generateFull("SELECT max('a', 1);").warnings.empty());
    REQUIRE(generateFull("SELECT a FROM users WHERE max(1, 'a') = 'a';").warnings.empty());
}

// sqlite_orm declares every condition `bool`, and an EXISTS a call reduces with its other arguments
// is cast to one, but codegen left such an argument untyped: next to a text or a NULL there is no
// `std::common_type`, and `coalesce(&T::b, c(&T::a) > 1)` did not compile while codegen reported
// nothing (card 626). The same went for a COALESCE, IFNULL, NULLIF or IIF sqlite_orm types itself,
// nested in another one. Values checked in "runtime: a condition next to a text or a NULL in a call
// typed by its arguments reads back the value SQLite answers".
TEST_CASE("codegen: a condition next to a text or a NULL spells the type of the call it is reduced in") {
    constexpr std::string_view schema = "CREATE TABLE t(a INTEGER, b TEXT); CREATE TABLE u(b INTEGER, c TEXT); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql));
    };

    auto result = lastOf("SELECT coalesce(b, a > 1) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<std::string>(&T::b, c(&T::a) > 1)));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<std::string>` next to a condition typed "
            "`bool` has none, so the call is generated as "
            "`coalesce<std::string>(…)` — a number comes back as its digits. Spell the result type the call answers "
            "with where it is known");

    result = lastOf("SELECT coalesce(a > 1, 'x') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(c(&T::a) > 1, \"x\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a condition typed `bool` next to a `const char*` has none, so the call is "
            "generated as "
            "`coalesce<std::string>(…)` — a number comes back as its digits. Spell the result type the call answers "
            "with where it is known");

    result = lastOf("SELECT ifnull(b, a > 1) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(ifnull<std::string>(&T::b, c(&T::a) > 1)));");
    REQUIRE(result.warnings.size() == 1);

    // Every condition is one `bool`: a NOT, an IS NULL, a BETWEEN, an IN, a LIKE, an AND.
    REQUIRE(lastOf("SELECT coalesce(NOT a, 'x') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(not column<T>(&T::a), \"x\"));");
    REQUIRE(lastOf("SELECT coalesce(a IS NULL, 'x') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(is_null(&T::a), \"x\"));");
    REQUIRE(lastOf("SELECT coalesce(a BETWEEN 1 AND 2, 'x') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(between(&T::a, 1, 2), \"x\"));");
    REQUIRE(lastOf("SELECT coalesce(a IN (1, 2), 'x') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(in(&T::a, {1, 2}), \"x\"));");
    REQUIRE(lastOf("SELECT coalesce(b LIKE 'x', 'x') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(like(&T::b, \"x\"), \"x\"));");
    REQUIRE(lastOf("SELECT coalesce(a > 1 AND a < 5, 'x') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(c(&T::a) > 1 and c(&T::a) < 5, "
            "\"x\"));");

    // Next to a NULL every argument that carries a value carries a `bool`, and that is spelled.
    result = lastOf("SELECT coalesce(a > 1, NULL) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<bool>(c(&T::a) > 1, nullptr)));");
    REQUIRE(result.warnings.empty());
    // A NULLIF answers its first argument, the condition.
    result = lastOf("SELECT nullif(a > 1, 'x') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(nullif<bool>(c(&T::a) > 1, \"x\")));");
    REQUIRE(result.warnings.empty());

    // The EXISTS cast to `bool` is the same type.
    result = lastOf("SELECT coalesce(b, EXISTS (SELECT b FROM u)) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(&T::b, "
                           "cast<bool>(exists(select(&U::b)))), from<T>());");
    REQUIRE(result.warnings.size() == 1);
    result = lastOf("SELECT coalesce(EXISTS (SELECT b FROM u), 'x') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(cast<bool>(exists(select(&U::b))), "
                           "\"x\"), from<T>());");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and an EXISTS cast to `bool` next to a `const char*` has none, so the call is "
            "generated as "
            "`coalesce<std::string>(…)` — a number comes back as its digits. Spell the result type the call answers "
            "with where it is known");
    result = lastOf("SELECT coalesce(EXISTS (SELECT b FROM u), NULL) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<bool>(cast<bool>(exists(select(&U::b))), "
                           "nullptr), from<T>());");
    REQUIRE(result.warnings.empty());

    // A call sqlite_orm types itself is typed as the common type of its arguments.
    result = lastOf("SELECT coalesce(nullif(a > 1, 1), 'y') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullif(c(&T::a) > 1, 1), \"y\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a `nullif` call typed `std::optional<int>` next to a `const char*` has "
            "none, so the call is generated as "
            "`coalesce<std::string>(…)` — a number comes back as its digits. Spell the result type the call answers "
            "with where it is known");
    result = lastOf("SELECT coalesce(nullif(EXISTS (SELECT b FROM u), 1), 'y') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullif(cast<bool>(exists("
                           "select(&U::b))), 1), \"y\"), from<T>());");
    REQUIRE(result.warnings.size() == 1);
    result = lastOf("SELECT coalesce(nullif(a, 1), 'y') FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<std::string>(nullif(&T::a, 1), \"y\"));");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a `nullif` call typed `std::optional<int64_t>` next to a `const char*` has "
            "none, so the call is generated as "
            "`coalesce<std::string>(…)` — a number comes back as its digits. Spell the result type the call answers "
            "with where it is known");
    REQUIRE(lastOf("SELECT coalesce(ifnull(a, 1), 'y') FROM t;").code ==
            "auto rows = storage.select(coalesce<std::string>(ifnull(&T::a, 1), \"y\"));");

    // A NULLIF is declared the `std::optional` of its arguments' common type, a plain one included:
    // an `std::optional<int>` next to a nullable column of another type has no common type either.
    constexpr std::string_view realSchema = "CREATE TABLE t(a INTEGER, b TEXT, r REAL); ";
    const auto realLastOf = [realSchema](std::string_view sql) {
        return generateLastOfBatch(std::string(realSchema) + std::string(sql));
    };
    result = realLastOf("SELECT coalesce(nullif(a > 1, 1), a) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(c(&T::a) > 1, 1), &T::a)));");
    REQUIRE(result.warnings.empty());
    result = realLastOf("SELECT coalesce(nullif(a > 1, 1), r) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(coalesce<double>(nullif(c(&T::a) > 1, 1), &T::r)));");
    REQUIRE(result.warnings.empty());
    result = realLastOf("SELECT coalesce(nullif(1, 2), r) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<double>(nullif(1, 2), &T::r)));");
    REQUIRE(result.warnings.empty());
    result = realLastOf("SELECT ifnull(nullif(2, 3), a) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(ifnull<int64_t>(nullif(2, 3), &T::a)));");
    REQUIRE(result.warnings.empty());
    // Two conditions make an `std::optional<bool>`, which would read the 7 back as `true`.
    result = realLastOf("SELECT coalesce(nullif(a > 1, a > 2), 7) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(coalesce<int>(nullif(c(&T::a) > 1, c(&T::a) > 2), 7));");
    REQUIRE(result.warnings.empty());
    // Over a nullable column the NULLIF already is that column's `std::optional`.
    REQUIRE(realLastOf("SELECT coalesce(nullif(a, 1), a) FROM t;").code ==
            "auto rows = storage.select(coalesce(nullif(&T::a, 1), &T::a));");
    REQUIRE(realLastOf("SELECT coalesce(nullif('a', 'b'), b) FROM t;").code ==
            "auto rows = storage.select(coalesce(nullif(\"a\", \"b\"), &T::b));");

    // Next to a NOT NULL INTEGER the `std::optional<int>` is the common type, and an `int64_t` read
    // through it is cut to 32 bits — 3000000000 came back as -1294967296 (card 642) —, so the call
    // spells the wider number.
    constexpr std::string_view notNullSchema = "CREATE TABLE t(a INTEGER, n INTEGER NOT NULL); ";
    const auto notNullLastOf = [notNullSchema](std::string_view sql) {
        return generateLastOfBatch(std::string(notNullSchema) + std::string(sql));
    };
    result = notNullLastOf("SELECT coalesce(nullif(n > 1, 1), n) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(c(&T::n) > 1, 1), &T::n)));");
    REQUIRE(result.warnings.empty());
    result = notNullLastOf("SELECT coalesce(nullif(1, 1), n) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(1, 1), &T::n)));");
    REQUIRE(result.warnings.empty());
    result = notNullLastOf("SELECT ifnull(nullif(n > 1, 1), n) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(ifnull<int64_t>(nullif(c(&T::n) > 1, 1), &T::n)));");
    REQUIRE(result.warnings.empty());
    result = notNullLastOf("SELECT coalesce(n, nullif(1, 1)) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce<int64_t>(&T::n, nullif(1, 1))));");
    REQUIRE(result.warnings.empty());

    // Where a common type is there, the call is left for sqlite_orm to type.
    REQUIRE(lastOf("SELECT coalesce(a > 1, 2) FROM t;").code ==
            "auto rows = storage.select(coalesce(c(&T::a) > 1, 2));");
    REQUIRE(lastOf("SELECT coalesce(a, a > 1) FROM t;").code ==
            "auto rows = storage.select(coalesce(&T::a, c(&T::a) > 1));");
    REQUIRE(lastOf("SELECT coalesce(nullif(a, 1), 2) FROM t;").code ==
            "auto rows = storage.select(coalesce(nullif(&T::a, 1), 2));");
}

// sqlite_orm types COALESCE, IFNULL and IIF as the common type of the arguments they reduce, and
// a condition is a `bool` however NULL its column is, so over conditions alone the call was a
// `bool` that read a NULL row back as 0 (card 641). Where the common type holds no NULL the call is
// widened the way a lone condition is, and only where SQLite can answer NULL: COALESCE and IFNULL
// answer one only where every argument may.
TEST_CASE("codegen: a coalesce, ifnull or iif over conditions alone is widened") {
    constexpr std::string_view schema = "CREATE TABLE t(a INTEGER, b TEXT); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql));
    };
    auto result = lastOf("SELECT coalesce(a > 1, a < 0) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, c(&T::a) < 0)));");
    REQUIRE(result.warnings.empty());
    result = lastOf("SELECT ifnull(a > 1, a < 0) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(ifnull(c(&T::a) > 1, c(&T::a) < 0)));");
    REQUIRE(result.warnings.empty());
    result = lastOf("SELECT iif(b = 'x', a > 1, a < 0) FROM t;");
    REQUIRE(result.code ==
            "auto rows = storage.select(as_optional(iif(c(&T::b) == \"x\", c(&T::a) > 1, c(&T::a) < 0)));");
    REQUIRE(result.warnings.empty());

    // A constant among the arguments is what COALESCE and IFNULL answer where the rest is NULL.
    REQUIRE(lastOf("SELECT coalesce(a > 1, 0) FROM t;").code ==
            "auto rows = storage.select(coalesce(c(&T::a) > 1, 0));");
    REQUIRE(lastOf("SELECT ifnull(a > 1, b IS NULL) FROM t;").code ==
            "auto rows = storage.select(ifnull(c(&T::a) > 1, is_null(&T::b)));");
    // A nullable column makes the common type an `std::optional` already.
    REQUIRE(lastOf("SELECT coalesce(a, a > 1) FROM t;").code ==
            "auto rows = storage.select(coalesce(&T::a, c(&T::a) > 1));");
    REQUIRE(lastOf("SELECT nullif(a > 1, 0) FROM t;").code == "auto rows = storage.select(nullif(c(&T::a) > 1, 0));");

    // An operator and a call are typed `double` and `int` beside a condition however NULL the row is.
    REQUIRE(lastOf("SELECT coalesce(a + 1, a > 1) FROM t;").code ==
            "auto rows = storage.select(as_optional(coalesce(c(&T::a) + 1, c(&T::a) > 1)));");
    REQUIRE(lastOf("SELECT coalesce(a > 1, a + 1) FROM t;").code ==
            "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, c(&T::a) + 1)));");
    REQUIRE(lastOf("SELECT coalesce(a + 0.5, a > 1) FROM t;").code ==
            "auto rows = storage.select(as_optional(coalesce(c(&T::a) + 0.5, c(&T::a) > 1)));");
    REQUIRE(lastOf("SELECT coalesce(length(b), a > 1) FROM t;").code ==
            "auto rows = storage.select(as_optional(coalesce(length(&T::b), c(&T::a) > 1)));");
    REQUIRE(lastOf("SELECT iif(1, length(b), 2) FROM t;").code ==
            "auto rows = storage.select(as_optional(iif(1, length(&T::b), 2)));");
    // A nullable column beside them makes the common type an `std::optional` already.
    REQUIRE(lastOf("SELECT coalesce(a, a + 1) FROM t;").code ==
            "auto rows = storage.select(coalesce(&T::a, c(&T::a) + 1));");
}

// sqlite_orm types a scalar subquery as its one result column, so a subquery over a NOT NULL
// column next to a condition leaves the common type without a NULL: the call was taken for one
// typed nullably already and read a NULL row back as 0 (card 671). A nullable column and a
// `max(...)` typed `std::unique_ptr` keep the call nullable, and a bind parameter is a variable of
// a type this layer does not know.
TEST_CASE("codegen: a coalesce, ifnull or iif over a scalar subquery of a NOT NULL column is widened") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql));
    };
    auto result = lastOf("SELECT coalesce(a > 1, (SELECT x FROM u WHERE id = 9)) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, select(&U::x, "
                           "where(c(&U::id) == 9)))), from<T>());");
    REQUIRE(result.warnings.empty());
    REQUIRE(lastOf("SELECT ifnull(a > 10, (SELECT x FROM u WHERE u.id = t.a)) FROM t;").code ==
            "auto rows = storage.select(as_optional(ifnull(c(&T::a) > 10, select(&U::x, from<U>(), "
            "where(c(&U::id) == &T::a)))), from<T>());");
    REQUIRE(lastOf("SELECT iif(a = 7, a > 1, (SELECT x FROM u WHERE id = 9)) FROM t;").code ==
            "auto rows = storage.select(as_optional(iif(c(&T::a) == 7, c(&T::a) > 1, select(&U::x, "
            "where(c(&U::id) == 9)))), from<T>());");
    REQUIRE(lastOf("SELECT coalesce(a > 1, (SELECT x + 1 FROM u)) FROM t;").code ==
            "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, select(c(&U::x) + 1))), from<T>());");

    // A nullable column makes the common type an `std::optional` already.
    REQUIRE(lastOf("SELECT coalesce(a > 1, (SELECT a FROM t WHERE id = 1)) FROM t;").code ==
            "auto rows = storage.select(coalesce(c(&T::a) > 1, select(&T::a, where(c(&T::id) == 1))));");
    REQUIRE(lastOf("SELECT coalesce(a > 1, ?) FROM t;").code ==
            "auto rows = storage.select(coalesce(c(&T::a) > 1, bindParam1));");
}

// A NOT NULL column of the right side of a LEFT JOIN is NULL in a row with no match, so the schema
// does not rule a NULL out of a COALESCE or an IIF over one (card 641 review).
TEST_CASE("codegen: a coalesce or iif over NOT NULL columns of a LEFT JOIN is widened") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT coalesce(u.x, u.y) FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(coalesce<std::string>(&U::x, &U::y)), "
            "left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT iif(t.a > 1, u.x, u.y) FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(iif<std::string>(c(&T::a) > 1, &U::x, &U::y)), "
            "left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT coalesce(u.x, 0) FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(coalesce(&U::x, 0), left_join<U>(on(c(&U::id) == &T::a)));");
}

// A NOT NULL column read off the right side of a LEFT JOIN is NULL in a row with no match, and its
// field holds no NULL, so the column is widened on its own (card 669): `&U::y` read such a row
// back as "". The left side and an inner join keep the field as it is.
TEST_CASE("codegen: a NOT NULL column of the right side of a LEFT JOIN is widened") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT t.id, u.x FROM t LEFT OUTER JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(columns(&T::id, as_optional(&U::x)), "
            "left_outer_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT v.y FROM t LEFT JOIN u AS v ON v.id = t.a;") ==
            "auto rows = storage.select(as_optional(alias_column<alias_a<U>>(&U::y)), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT lag(u.x, 1, 0) OVER (ORDER BY t.id) FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(lag(&U::x, 1, 0).over(order_by(&T::id))), "
            "left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(
        lastOf("SELECT u.x FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;") ==
        "auto rows = storage.select(union_all(select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a))), "
        "select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.y FROM t JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(&U::y, join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u.y FROM u LEFT JOIN t ON t.a = u.id;") ==
            "auto rows = storage.select(&U::y, left_join<T>(on(c(&T::a) == &U::id)));");
}

// A star over the right side of a LEFT JOIN reads its NOT NULL columns as NULL in a row with no
// match, which `asterisk<U>()` read back as 0 and "" through the fields of `U` (card 715): the star
// stands for the columns of `u`, widened one by one. The left side and an inner join keep the star.
TEST_CASE("codegen: a star over the right side of a LEFT JOIN is spelled out and widened") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.* FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(columns(&U::id, as_optional(&U::x), as_optional(&U::y)), "
            "left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u.*, t.id FROM t LEFT OUTER JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(columns(&U::id, as_optional(&U::x), as_optional(&U::y), &T::id), "
            "left_outer_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT z.* FROM t LEFT JOIN u AS z ON z.id = t.a;") ==
            "auto rows = storage.select(columns(alias_column<alias_a<U>>(&U::id), "
            "as_optional(alias_column<alias_a<U>>(&U::x)), as_optional(alias_column<alias_a<U>>(&U::y))), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT t.* FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(asterisk<T>(), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u.* FROM u LEFT JOIN t ON t.a = u.id;") ==
            "auto rows = storage.select(asterisk<U>(), left_join<T>(on(c(&T::a) == &U::id)));");
    REQUIRE(lastOf("SELECT u.* FROM t JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(asterisk<U>(), join<U>(on(c(&U::id) == &T::a)));");
}

// A star in an arm of a compound stands for the columns it reads, and a column of the right side of
// a LEFT JOIN is widened in every arm that reads it (card 729): `u.* FROM t LEFT JOIN u UNION ALL *
// FROM u` gave up on the star and read a row with no match back as NULL, 0, "" through the
// `asterisk<U>()` arm. Every star of the compound is spelled out where it widens a column, and stays
// where it does not, or where the batch does not declare the columns it reads.
TEST_CASE("codegen: a star in an arm of a compound is spelled out beside a widened LEFT JOIN column") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.* FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.* FROM u;") ==
            "auto rows = storage.select(union_all(select(columns(&U::id, as_optional(&U::x), as_optional(&U::y)), "
            "left_join<U>(on(c(&U::id) == &T::a))), "
            "select(columns(&U::id, as_optional(&U::x), as_optional(&U::y)))));");
    REQUIRE(lastOf("SELECT * FROM u UNION SELECT u.* FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_(select(columns(&U::id, as_optional(&U::x), as_optional(&U::y))), "
            "select(columns(&U::id, as_optional(&U::x), as_optional(&U::y)), "
            "left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT z.* FROM t LEFT JOIN u AS z ON z.id = t.a UNION ALL SELECT * FROM u;") ==
            "auto rows = storage.select(union_all(select(columns(alias_column<alias_a<U>>(&U::id), "
            "as_optional(alias_column<alias_a<U>>(&U::x)), as_optional(alias_column<alias_a<U>>(&U::y))), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a))), "
            "select(columns(&U::id, as_optional(&U::x), as_optional(&U::y)))));");
    REQUIRE(lastOf("SELECT * FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT * FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(columns(&T::id, &T::a, &U::id, as_optional(&U::x), "
            "as_optional(&U::y)), left_join<U>(on(c(&U::id) == &T::a))), select(columns(&T::id, &T::a, &U::id, "
            "as_optional(&U::x), as_optional(&U::y)), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(
        lastOf("SELECT * FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT t.*, u.* FROM t JOIN u ON u.id = t.a;") ==
        "auto rows = storage.select(union_all(select(columns(&T::id, &T::a, &U::id, as_optional(&U::x), "
        "as_optional(&U::y)), left_join<U>(on(c(&U::id) == &T::a))), select(columns(&T::id, &T::a, &U::id, "
        "as_optional(&U::x), as_optional(&U::y)), join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.*, 1 FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT *, 2 FROM u;") ==
            "auto rows = storage.select(union_all(select(columns(&U::id, as_optional(&U::x), as_optional(&U::y), 1), "
            "left_join<U>(on(c(&U::id) == &T::a))), "
            "select(columns(&U::id, as_optional(&U::x), as_optional(&U::y), 2))));");
    REQUIRE(lastOf("SELECT * FROM u UNION ALL SELECT u.* FROM u;") ==
            "auto rows = storage.select(union_all(select(asterisk<U>()), select(asterisk<U>())));");
    REQUIRE(lastOf("SELECT u.* FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT * FROM v;") ==
            "auto rows = storage.select(union_all(select(columns(&U::id, &U::x, &U::y), "
            "left_join<U>(on(c(&U::id) == &T::a))), select(asterisk<V>())));");
}

// A column is typed by the field it names over the FROM of its own arm, so arms reading the same
// field over different FROM clauses are widened together where one of them is the right side of a
// LEFT JOIN (card 669): `u.x FROM u UNION ALL u.x FROM t LEFT JOIN u` read the NULL of the second
// arm back as 0. Arms reading NOT NULL columns over no LEFT JOIN keep the field as it is.
TEST_CASE("codegen: a NOT NULL LEFT JOIN column is widened in every arm of a compound over other sources") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, s TEXT NOT NULL); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.x FROM u UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::x)), "
            "select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.x FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.x FROM u;") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a))), "
            "select(as_optional(&U::x))));");
    REQUIRE(lastOf("SELECT u.y FROM u UNION SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_(select(as_optional(&U::y)), "
            "select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT t.s FROM t UNION ALL SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(&T::s)), "
            "select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT y FROM u UNION ALL SELECT v.y FROM t LEFT JOIN u AS v ON v.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::y)), "
            "select(as_optional(alias_column<alias_a<U>>(&U::y)), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.id, u.y FROM u UNION ALL SELECT t.id, u.y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(columns(&U::id, as_optional(&U::y))), "
            "select(columns(&T::id, as_optional(&U::y)), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.x FROM u UNION ALL SELECT u.x FROM t JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(&U::x), select(&U::x, join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.x FROM u UNION ALL SELECT u.x FROM t, u WHERE u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(&U::x), "
            "select(&U::x, cross_join<U>(), where(c(&U::id) == &T::a))));");
}

// A string literal arm is read back as the `std::string` a TEXT field is, so beside a NOT NULL
// column of the right side of a LEFT JOIN it is widened with it (card 714): the arm went untyped and
// `u.y UNION ALL 'q'` read the NULL of `u.y` back as "". Beside an arm of another type, or beside a
// column that holds no NULL, the arms stay as written.
TEST_CASE("codegen: a string literal arm is widened beside a NOT NULL LEFT JOIN column of a compound") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, s TEXT NOT NULL); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.y FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT 'q';") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a))), "
            "select(as_optional(\"q\"))));");
    REQUIRE(lastOf("SELECT 'q' UNION SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_(select(as_optional(\"q\")), "
            "select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.y, u.x FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT 'q', 3;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(&U::y), as_optional(&U::x)), "
            "left_join<U>(on(c(&U::id) == &T::a))), select(columns(as_optional(\"q\"), 3))));");
    REQUIRE(lastOf("SELECT t.s FROM t UNION ALL SELECT 'q';") ==
            "auto rows = storage.select(union_all(select(&T::s), select(\"q\")));");
    REQUIRE(lastOf("SELECT 'p' UNION ALL SELECT 'q';") ==
            "auto rows = storage.select(union_all(select(\"p\"), select(\"q\")));");
}

// A NULL arm is generated as `nullptr`, which converts to the `std::string` of a string arm beside
// it, so `'q' UNION ALL NULL` read the NULL back as "" (card 732). The NULL arm now widens the arms
// of a value, which the `nullptr` still converts to; an arm already optional stays as written. A
// column of numbers, which no `nullptr` converts to, casts the NULL instead (card 734).
TEST_CASE("codegen: a NULL literal arm widens the string arms of a compound") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT 'q' UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(as_optional(\"q\")), select(nullptr)));");
    REQUIRE(lastOf("SELECT u.y FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a))), "
            "select(nullptr)));");
    REQUIRE(lastOf("SELECT NULL UNION SELECT u.y FROM u;") ==
            "auto rows = storage.select(union_(select(nullptr), select(as_optional(&U::y))));");
    REQUIRE(lastOf("SELECT u.y, u.x FROM u UNION ALL SELECT NULL, 5;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(&U::y), &U::x)), "
            "select(columns(nullptr, 5))));");
    REQUIRE(lastOf("SELECT 'p' UNION ALL SELECT NULL UNION ALL SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(\"p\")), select(nullptr), "
            "select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT t.b FROM t UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(&T::b), select(nullptr)));");
    REQUIRE(lastOf("SELECT 1 UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(1), select(cast<std::optional<int>>(nullptr))));");
    REQUIRE(lastOf("SELECT NULL UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(nullptr), select(nullptr)));");
}

// A NULL arm beside arms of numbers was generated as `nullptr`, which converts to no number, so
// `1 UNION ALL NULL` had no common type and did not compile (card 734). The NULL arm is cast to the
// `std::optional` of the arithmetic type of the column, which the other arms convert to as they are.
// Where the rows of several columns cross (`NULL, 1 UNION ALL 2, NULL`), the arms of a value beside
// such a NULL arm move to `std::optional` too, so that the rows meet, and are cast to the type of the
// NULL arm where theirs differs (`3` beside `2.5`, a row id beside an `int64_t`).
TEST_CASE("codegen: a NULL literal arm beside arms of numbers is cast to their optional type") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT 2.5 UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(2.5), select(cast<std::optional<double>>(nullptr))));");
    REQUIRE(lastOf("SELECT t.a FROM t UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(&T::a), select(cast<std::optional<int64_t>>(nullptr))));");
    REQUIRE(lastOf("SELECT u.x FROM u UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(&U::x), select(cast<std::optional<int64_t>>(nullptr))));");
    REQUIRE(lastOf("SELECT t.a > 1 FROM t UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(as_optional(c(&T::a) > 1)), "
            "select(cast<std::optional<bool>>(nullptr))));");
    REQUIRE(lastOf("SELECT NULL UNION ALL SELECT 1;") ==
            "auto rows = storage.select(union_all(select(cast<std::optional<int>>(nullptr)), select(1)));");
    REQUIRE(lastOf("SELECT 1 UNION ALL SELECT 2.5 UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(1), select(2.5), "
            "select(cast<std::optional<double>>(nullptr))));");
    REQUIRE(lastOf("SELECT u.x FROM u UNION ALL SELECT NULL UNION ALL SELECT t.a FROM t;") ==
            "auto rows = storage.select(union_all(select(&U::x), select(cast<std::optional<int64_t>>(nullptr)), "
            "select(&T::a)));");
    REQUIRE(lastOf("SELECT u.y, u.x FROM u UNION ALL SELECT 'q', NULL;") ==
            "auto rows = storage.select(union_all(select(columns(&U::y, &U::x)), "
            "select(columns(\"q\", cast<std::optional<int64_t>>(nullptr)))));");
    REQUIRE(lastOf("SELECT t.a & 3 FROM t UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(as_optional(c(&T::a) & 3)), "
            "select(cast<std::optional<int>>(nullptr))));");
    REQUIRE(
        lastOf("SELECT u.rowid FROM u UNION ALL SELECT NULL;") ==
        "auto rows = storage.select(union_all(select(rowid<U>()), select(cast<std::optional<int64_t>>(nullptr))));");
    REQUIRE(lastOf("SELECT NULL, 1 UNION ALL SELECT 2, NULL;") ==
            "auto rows = storage.select(union_all(select(columns(cast<std::optional<int>>(nullptr), as_optional(1))), "
            "select(columns(as_optional(2), cast<std::optional<int>>(nullptr)))));");
    REQUIRE(lastOf("SELECT u.x, 2.5, u.y FROM u UNION ALL SELECT NULL, NULL, NULL;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(&U::x), as_optional(2.5), "
            "as_optional(&U::y))), select(columns(cast<std::optional<int64_t>>(nullptr), "
            "cast<std::optional<double>>(nullptr), nullptr))));");
    REQUIRE(lastOf("SELECT NULL, NULL UNION ALL SELECT 1, 'q';") ==
            "auto rows = storage.select(union_all(select(columns(cast<std::optional<int>>(nullptr), nullptr)), "
            "select(columns(as_optional(1), as_optional(\"q\")))));");
    REQUIRE(lastOf("SELECT 1, NULL, 3 UNION ALL SELECT NULL, 2, NULL UNION ALL SELECT 4, 5, 6;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(1), cast<std::optional<int>>(nullptr), "
            "as_optional(3))), select(columns(cast<std::optional<int>>(nullptr), as_optional(2), "
            "cast<std::optional<int>>(nullptr))), select(columns(as_optional(4), as_optional(5), as_optional(6)))));");
    REQUIRE(lastOf("SELECT NULL, 1 UNION ALL SELECT 2.5, NULL UNION ALL SELECT 3, 4.5;") ==
            "auto rows = storage.select(union_all(select(columns(cast<std::optional<double>>(nullptr), "
            "as_optional(cast<double>(1)))), select(columns(as_optional(2.5), cast<std::optional<double>>(nullptr))), "
            "select(columns(as_optional(cast<double>(3)), as_optional(4.5)))));");
    REQUIRE(lastOf("SELECT u.rowid, NULL FROM u UNION ALL SELECT NULL, u.x FROM u;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(rowid<U>())), "
            "cast<std::optional<int64_t>>(nullptr))), select(columns(cast<std::optional<int64_t>>(nullptr), "
            "as_optional(&U::x)))));");
    REQUIRE(lastOf("SELECT NULL, 3000000000 UNION ALL SELECT 1, NULL;") ==
            "auto rows = storage.select(union_all(select(columns(cast<std::optional<int>>(nullptr), "
            "as_optional(cast<int64_t>(3000000000)))), select(columns(as_optional(1), "
            "cast<std::optional<int64_t>>(nullptr)))));");
    REQUIRE(lastOf("SELECT t.a > 1, NULL FROM t UNION ALL SELECT NULL, 2.5 UNION ALL SELECT 3, 4;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), "
            "cast<std::optional<double>>(nullptr))), select(columns(cast<std::optional<int>>(nullptr), 2.5)), "
            "select(columns(as_optional(3), 4))));");
    REQUIRE(lastOf("SELECT NULL, 1 EXCEPT SELECT 2.5, NULL;") ==
            "auto rows = storage.select(except(select(columns(cast<std::optional<double>>(nullptr), as_optional(1))), "
            "select(columns(as_optional(2.5), cast<std::optional<int>>(nullptr)))));");
    // Beside an arm sqlite_orm reads back as an `std::unique_ptr` the column of the NULL arm is the
    // `ifnull` one of card 747, and a NULL arm of another column is still cast.
    REQUIRE(lastOf("SELECT max(x) FROM u UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(max(&U::x), nullptr)), "
            "select(ifnull<std::optional<int64_t>>(nullptr, nullptr))));");
    REQUIRE(lastOf("SELECT NULL UNION ALL SELECT sum(a) FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(nullptr, nullptr)), "
            "select(ifnull<std::optional<int64_t>>(sum(&T::a), nullptr))));");
    REQUIRE(lastOf("SELECT max(x), NULL FROM u UNION ALL SELECT NULL, 1;") ==
            "auto rows = storage.select(union_all(select(columns(ifnull<std::optional<int64_t>>(max(&U::x), nullptr), "
            "cast<std::optional<int>>(nullptr))), select(columns(ifnull<std::optional<int64_t>>(nullptr, nullptr), "
            "1))));");
    REQUIRE(
        lastOf("SELECT NULL, 1 UNION ALL SELECT max(x), NULL FROM u UNION ALL SELECT 3, 4.5;") ==
        "auto rows = storage.select(union_all(select(columns(ifnull<std::optional<int64_t>>(nullptr, nullptr), 1)), "
        "select(columns(ifnull<std::optional<int64_t>>(max(&U::x), nullptr), cast<std::optional<double>>(nullptr))), "
        "select(columns(ifnull<std::optional<int64_t>>(3, nullptr), 4.5))));");
    REQUIRE(lastOf("SELECT sum(a), NULL FROM t UNION ALL SELECT NULL, 2 UNION ALL SELECT 1, 3.5;") ==
            "auto rows = storage.select(union_all(select(columns(ifnull<std::optional<int64_t>>(sum(&T::a), nullptr), "
            "cast<std::optional<double>>(nullptr))), select(columns(ifnull<std::optional<int64_t>>(nullptr, nullptr), "
            "2)), select(columns(ifnull<std::optional<int64_t>>(1, nullptr), 3.5))));");
}

// A NULL arm beside text is left `nullptr`, which converts to an `std::string`, but where the NULLs
// of several columns cross (`'a', NULL UNION ALL NULL, 'b'`) the rows read back
// `std::tuple<std::optional<std::string>, std::nullptr_t>` beside
// `std::tuple<std::nullptr_t, std::optional<std::string>>`, meet at no common type, and did not
// compile (card 737). Such a NULL arm is cast to `std::optional<std::string>` there; where the rows
// meet as written the NULL stays `nullptr`.
TEST_CASE("codegen: a NULL literal arm beside text is cast where the rows of a compound cross") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT 'a', NULL UNION ALL SELECT NULL, 'b';") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(\"a\"), "
            "cast<std::optional<std::string>>(nullptr))), select(columns(cast<std::optional<std::string>>(nullptr), "
            "as_optional(\"b\")))));");
    REQUIRE(lastOf("SELECT u.y, NULL FROM u UNION ALL SELECT NULL, u.y FROM u;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(&U::y), "
            "cast<std::optional<std::string>>(nullptr))), select(columns(cast<std::optional<std::string>>(nullptr), "
            "as_optional(&U::y)))));");
    REQUIRE(lastOf("SELECT NULL, 'p' UNION ALL SELECT 'q', NULL UNION ALL SELECT NULL, NULL;") ==
            "auto rows = storage.select(union_all(select(columns(cast<std::optional<std::string>>(nullptr), "
            "as_optional(\"p\"))), select(columns(as_optional(\"q\"), cast<std::optional<std::string>>(nullptr))), "
            "select(columns(cast<std::optional<std::string>>(nullptr), cast<std::optional<std::string>>(nullptr)))));");
    REQUIRE(lastOf("SELECT 'a', NULL UNION SELECT NULL, 'b';") ==
            "auto rows = storage.select(union_(select(columns(as_optional(\"a\"), "
            "cast<std::optional<std::string>>(nullptr))), select(columns(cast<std::optional<std::string>>(nullptr), "
            "as_optional(\"b\")))));");
    REQUIRE(lastOf("SELECT 'a', NULL, 1 UNION ALL SELECT NULL, 'b', NULL;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(\"a\"), "
            "cast<std::optional<std::string>>(nullptr), as_optional(1))), "
            "select(columns(cast<std::optional<std::string>>(nullptr), as_optional(\"b\"), "
            "cast<std::optional<int>>(nullptr)))));");
    REQUIRE(lastOf("SELECT u.y, NULL FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT NULL, 'b';") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(&U::y), "
            "cast<std::optional<std::string>>(nullptr)), left_join<U>(on(c(&U::id) == &T::a))), "
            "select(columns(cast<std::optional<std::string>>(nullptr), as_optional(\"b\")))));");
    REQUIRE(lastOf("SELECT t.b, NULL FROM t UNION ALL SELECT NULL, t.b FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(&T::b, cast<std::optional<std::string>>(nullptr))), "
            "select(columns(cast<std::optional<std::string>>(nullptr), &T::b))));");
    // The rows meet as written: the NULL beside text stays `nullptr`.
    REQUIRE(lastOf("SELECT 'a', 1 UNION ALL SELECT NULL, NULL;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(\"a\"), as_optional(1))), "
            "select(columns(nullptr, cast<std::optional<int>>(nullptr)))));");
    REQUIRE(lastOf("SELECT 'a', NULL UNION ALL SELECT NULL, 2;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(\"a\"), "
            "cast<std::optional<int>>(nullptr))), select(columns(nullptr, 2))));");
}

// A row id is generated as `rowid<U>()`, an `int64_t` that holds no NULL, and the right side of a
// LEFT JOIN reads it NULL in a row with no match (card 680): `u.rowid` read such a row back as 0. It
// is widened as a NOT NULL column is — on its own, in the arms of a compound, under a scalar
// subquery that may answer no row and under `lag` — while the left side, an inner join and a
// `coalesce` with a default keep it as it is.
TEST_CASE("codegen: a row id of the right side of a LEFT JOIN is widened") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(rowid<U>()), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u.oid FROM t LEFT OUTER JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(oid<U>()), left_outer_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u._rowid_ + 1 FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(as_optional(c(_rowid_<U>()) + 1), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT coalesce(u.rowid, 0) FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(coalesce(rowid<U>(), 0), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT t.rowid FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(rowid<T>(), left_join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u.rowid FROM t JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(rowid<U>(), join<U>(on(c(&U::id) == &T::a)));");
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a UNION ALL "
                   "SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(rowid<U>()), left_join<U>(on(c(&U::id) == "
            "&T::a))), select(as_optional(rowid<U>()), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT t.rowid FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(rowid<U>()), left_join<U>(on(c(&U::id) == "
            "&T::a))), select(as_optional(rowid<T>()))));");
    REQUIRE(lastOf("SELECT rowid FROM t UNION SELECT u.oid FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_(select(as_optional(rowid<T>())), "
            "select(as_optional(oid<U>()), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT t.rowid FROM t UNION ALL SELECT u.rowid FROM t JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(rowid<T>()), "
            "select(rowid<U>(), join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastOf("SELECT (SELECT u.rowid FROM u WHERE u.id = t.a) FROM t;") ==
            "auto rows = storage.select(as_optional(select(rowid<U>(), from<U>(), where(c(&U::id) == &T::a))), "
            "from<T>());");
    REQUIRE(lastOf("SELECT lag(t.rowid) OVER (ORDER BY t.id) FROM t;") ==
            "auto rows = storage.select(as_optional(lag(rowid<T>()).over(order_by(&T::id))));");
}

// The row id of an alias is no `rowid<A>()`: where its table has a rowid alias, it is written as
// that column, `alias_column<alias_a<U>>(&U::id)`, and read back as the field `U::id` is — a
// `std::optional<int64_t>` already, which wants no `as_optional` over a LEFT JOIN (card 680). It
// was typed as the `int64_t` of `rowid<U>()`: the result read back a `std::optional` of a
// `std::optional`, and beside a plain row id in a compound did not compile. A rowid alias declared
// NOT NULL is widened as any NOT NULL column is.
TEST_CASE("codegen: a row id of an alias of the right side of a LEFT JOIN is read as its rowid alias") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, t_id INTEGER, x INTEGER NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT z.rowid FROM t LEFT JOIN u z ON z.t_id = t.id;") ==
            "auto rows = storage.select(alias_column<alias_a<U>>(&U::id), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id)));");
    REQUIRE(lastOf("SELECT z.oid FROM t LEFT JOIN u z ON z.t_id = t.id;") ==
            "auto rows = storage.select(alias_column<alias_a<U>>(&U::id), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id)));");
    REQUIRE(lastOf("SELECT z.rowid FROM u y LEFT JOIN u z ON z.t_id = y.id;") ==
            "auto rows = storage.select(alias_column<alias_b<U>>(&U::id), from<alias_a<U>>(), "
            "left_join<alias_b<U>>(on(alias_column<alias_b<U>>(&U::t_id) == alias_column<alias_a<U>>(&U::id))));");
    REQUIRE(lastOf("SELECT z.rowid FROM t LEFT JOIN u z ON z.t_id = t.id UNION ALL SELECT 1;") ==
            "auto rows = storage.select(union_all(select(alias_column<alias_a<U>>(&U::id), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id))), select(1)));");
    REQUIRE(lastOf("SELECT z.rowid, t.a > 1 FROM t LEFT JOIN u z ON z.t_id = t.id "
                   "UNION ALL SELECT t.rowid, 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(alias_column<alias_a<U>>(&U::id), "
            "as_optional(c(&T::a) > 1)), left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id))), "
            "select(columns(rowid<T>(), 1))));");
    REQUIRE(lastOf("SELECT rowid FROM u z UNION ALL SELECT 1;") ==
            "auto rows = storage.select(union_all(select(alias_column<alias_a<U>>(&U::id)), select(1)));");

    constexpr std::string_view notNullSchema =
        "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
        "CREATE TABLE u(id INTEGER PRIMARY KEY NOT NULL, t_id INTEGER, x INTEGER NOT NULL); ";
    const auto notNullLastOf = [notNullSchema](std::string_view sql) {
        return generateLastOfBatch(std::string(notNullSchema) + std::string(sql)).code;
    };
    REQUIRE(notNullLastOf("SELECT z.rowid FROM t LEFT JOIN u z ON z.t_id = t.id;") ==
            "auto rows = storage.select(as_optional(alias_column<alias_a<U>>(&U::id)), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id)));");
    REQUIRE(notNullLastOf("SELECT z._rowid_ FROM u y LEFT JOIN u z ON z.t_id = y.id;") ==
            "auto rows = storage.select(as_optional(alias_column<alias_b<U>>(&U::id)), from<alias_a<U>>(), "
            "left_join<alias_b<U>>(on(alias_column<alias_b<U>>(&U::t_id) == alias_column<alias_a<U>>(&U::id))));");
    REQUIRE(notNullLastOf("SELECT z.rowid, t.a > 1 FROM t LEFT JOIN u z ON z.t_id = t.id "
                          "UNION ALL SELECT t.rowid, 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(alias_column<alias_a<U>>(&U::id)), "
            "c(&T::a) > 1), left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id))), "
            "select(columns(as_optional(cast<int64_t>(rowid<T>())), as_optional(1)))));");
}

// sqlite_orm reads `rowid<T>()` back as SQLite's `sqlite_int64`, a `long long`, and an INTEGER field
// as `int64_t`, a `long` on Linux. The `std::optional` of either converts to the other, and so does
// an `std::tuple` row of either, so a row id widened beside a widened field, or beside one in a row,
// left the compound with no common type (card 680). A row id, and a call typed as one, beside an
// arm reading an `int64_t` field is cast to `int64_t`; beside a literal or another row id it is not.
TEST_CASE("codegen: a row id beside an INTEGER column of a compound is cast to int64_t") {
    constexpr std::string_view schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, n INTEGER NOT NULL); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, t_id INTEGER, x INTEGER NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL "
                   "SELECT u.x FROM t LEFT JOIN u ON u.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<U>())), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(as_optional(&U::x), "
            "left_join<U>(on(c(&U::t_id) == &T::id)))));");
    REQUIRE(lastOf("SELECT t.rowid FROM t UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<T>()))), "
            "select(as_optional(&U::x), left_join<U>(on(c(&U::t_id) == &T::id)))));");
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL SELECT t.n FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<U>())), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(as_optional(&T::n))));");
    REQUIRE(lastOf("SELECT u.x FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL "
                   "SELECT u.oid FROM t LEFT JOIN u ON u.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::x), left_join<U>(on(c(&U::t_id) == "
            "&T::id))), select(as_optional(cast<int64_t>(oid<U>())), left_join<U>(on(c(&U::t_id) == &T::id)))));");
    REQUIRE(lastOf("SELECT likely(u.rowid) FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL "
                   "SELECT u.x FROM t LEFT JOIN u ON u.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(likely(rowid<U>()))), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(as_optional(&U::x), "
            "left_join<U>(on(c(&U::t_id) == &T::id)))));");
    REQUIRE(lastOf("SELECT t.rowid FROM t UNION ALL SELECT t.n FROM t;") ==
            "auto rows = storage.select(union_all(select(cast<int64_t>(rowid<T>())), select(&T::n)));");
    REQUIRE(lastOf("SELECT t.n, u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL "
                   "SELECT t.rowid, u.x FROM t LEFT JOIN u ON u.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(columns(&T::n, as_optional(cast<int64_t>(rowid<U>()))), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(columns(cast<int64_t>(rowid<T>()), "
            "as_optional(&U::x)), left_join<U>(on(c(&U::t_id) == &T::id)))));");
    REQUIRE(lastOf("SELECT u.rowid, t.a > 1 FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL SELECT t.n, 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(rowid<U>())), "
            "c(&T::a) > 1), left_join<U>(on(c(&U::t_id) == &T::id))), "
            "select(columns(as_optional(&T::n), as_optional(1)))));");
    // Beside a literal, a comparison or another row id the row id stays `rowid<T>()`.
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL SELECT 1;") ==
            "auto rows = storage.select(union_all(select(as_optional(rowid<U>()), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(1)));");
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL SELECT t.a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(rowid<U>()), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(c(&T::a) > 1)));");
    REQUIRE(lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL SELECT t.rowid FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(rowid<U>()), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(as_optional(rowid<T>()))));");

    // A rowid alias declared NOT NULL is an `int64_t` field like any other, the row id of an alias
    // of its table read as it.
    constexpr std::string_view notNullSchema =
        "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, n INTEGER NOT NULL); "
        "CREATE TABLE u(id INTEGER PRIMARY KEY NOT NULL, t_id INTEGER, x INTEGER NOT NULL); ";
    const auto notNullLastOf = [notNullSchema](std::string_view sql) {
        return generateLastOfBatch(std::string(notNullSchema) + std::string(sql)).code;
    };
    REQUIRE(notNullLastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL "
                          "SELECT z.rowid FROM t LEFT JOIN u z ON z.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<U>())), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(as_optional(alias_column<alias_a<U>>(&U::id)), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id)))));");
    REQUIRE(notNullLastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.t_id = t.id UNION ALL "
                          "SELECT u.id FROM t LEFT JOIN u ON u.t_id = t.id;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<U>())), "
            "left_join<U>(on(c(&U::t_id) == &T::id))), select(as_optional(&U::id), "
            "left_join<U>(on(c(&U::t_id) == &T::id)))));");
    REQUIRE(notNullLastOf("SELECT z.rowid FROM t LEFT JOIN u z ON z.t_id = t.id UNION ALL SELECT t.rowid FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(alias_column<alias_a<U>>(&U::id)), "
            "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::t_id) == &T::id))), "
            "select(as_optional(cast<int64_t>(rowid<T>())))));");

    const std::string comment =
        "A row id in an arm of a compound is generated as `cast<int64_t>(rowid<T>())` where another arm "
        "reads an INTEGER column in its place: sqlite_orm types a row id as SQLite's `sqlite_int64`, a "
        "`long long`, and the column as `int64_t`, a `long` on Linux, and an `std::optional` or an "
        "`std::tuple` row of either converts to the other, so the compound has no common type. A CAST "
        "to INTEGER keeps a row id and its NULL alike, so the CAST names the C++ type alone.";
    REQUIRE(
        generateLastOfBatch(std::string(schema) + "\nSELECT t.rowid FROM t UNION ALL SELECT t.n FROM t;").comments ==
        std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{2, 8}, 7}});
}

TEST_CASE("codegen: an EXISTS argument a function is typed by carries its comment") {
    const std::string comment =
        "An EXISTS argument of a function sqlite_orm types by its arguments is generated as "
        "`cast<bool>(exists(…))`, or `cast<int64_t>(exists(…))` as the first argument of a scalar "
        "MAX or MIN, which is typed by it alone: `exists_t` has no result type, so "
        "`coalesce(exists(…), 2)` does not compile. SQLite answers EXISTS with the INTEGER 0 or 1, "
        "and the CAST to INTEGER sqlite_orm writes for either type keeps both, typeof included.";
    REQUIRE(generateFull("SELECT coalesce(EXISTS (SELECT b FROM orders), 2) FROM users;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{1, 17}, 29}});
    // With both arguments cast the comment is one, standing at the first.
    REQUIRE(generateFull("SELECT ifnull(EXISTS (SELECT b FROM orders), EXISTS (SELECT c FROM orders)) FROM users;")
                .comments == std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{1, 15}, 29}});
    REQUIRE(generateFull("SELECT coalesce((EXISTS (SELECT b FROM orders)), 2) FROM users;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{1, 17}, 31}});
    REQUIRE(generateFull("SELECT iif(EXISTS (SELECT b FROM orders), 1, 2) FROM users;").comments.empty());
}

// The CAST is what a result column is read back with, so an expression nobody reads back — a
// WHERE, an ORDER BY, a GROUP BY — keeps the code the expression generator gives it.
TEST_CASE("codegen: the int64 cast is confined to the result columns of a select") {
    REQUIRE(generate("SELECT * FROM users WHERE a & 1;") ==
            "auto rows = storage.get_all<Users>(where(c(&Users::a) & 1));");
    REQUIRE(generate("SELECT a FROM users ORDER BY a & 1;") ==
            "auto rows = storage.select(&Users::a, order_by(c(&Users::a) & 1));");
}

// The CAST reaches a result column in every shape a select spells one, the way `as_optional` does.
TEST_CASE("codegen: the int64 cast reaches every form a result column is generated in") {
    REQUIRE(generate("SELECT a & 1 AS masked FROM users;") ==
            "struct MaskedAlias : sqlite_orm::alias_tag {\n"
            "    static const std::string& get() {\n"
            "        static const std::string res = \"masked\";\n"
            "        return res;\n"
            "    }\n"
            "};\n"
            "auto rows = storage.select(as<MaskedAlias>(as_optional(cast<int64_t>(c(&Users::a) & 1))));");
    REQUIRE(generate("SELECT DISTINCT a & 1 FROM users;") ==
            "auto rows = storage.select(distinct(as_optional(cast<int64_t>(c(&Users::a) & 1))));");
    REQUIRE(generate("SELECT a & 1, a | 2 FROM users;") ==
            "auto rows = storage.select(columns(as_optional(cast<int64_t>(c(&Users::a) & 1)), "
            "as_optional(cast<int64_t>(c(&Users::a) | 2))));");
}

// `+`, `-`, `*`, `/` and `%` have no such CAST: SQLite answers them with a REAL as soon as an
// operand is one, and a CAST would truncate that REAL instead of carrying it. sqlite_orm types
// them `double`, which holds every integer up to 2^53 and rounds the ones past it, so the column
// is generated as it was and the loss is reported. The underline covers the operator token, which
// is what the message names.
TEST_CASE("codegen: an arithmetic result column reports the double it is read back through") {
    REQUIRE(generateFull("SELECT a + 0 FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    REQUIRE(generateFull("SELECT a - 1 FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `-` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    REQUIRE(generateFull("SELECT a * 2 FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `*` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    REQUIRE(generateFull("SELECT a / 2 FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `/` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    REQUIRE(generateFull("SELECT a % a FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `%` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    // Several columns computed with the same operator report once, anchored at the first of them.
    REQUIRE(generateFull("SELECT a + 1, a + 2 FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    // A unary plus generates its operand's code, so the operand is the one the warning names and
    // is anchored at: the `+` of `a + 0`, at column 12, not the one the column starts with.
    REQUIRE(generateFull("SELECT +(a + 0) FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 12},
                               1}});
    // A negation reaches sqlite_orm as the subtraction `0 - x`, which is typed `double` too; the
    // minus sign of the SQL is the token the message names.
    REQUIRE(generateFull("SELECT -a FROM users;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `-` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 8},
                               1}});
}

// A `double` holds every integer up to 2^53, so an expression whose operands the SQL spells out is
// reported only when the arithmetic can leave that range. The bound is an upper bound on the
// magnitude of an INTEGER answer, and it is computed in the int64 domain SQLite computes in:
// carrying it in the `double` the warning is about would round it down past 2^53 and lose the very
// values it looks for. Each step saturates instead of growing, and an INTEGER SQLite cannot hold is
// a REAL, which reaches the caller exactly.
TEST_CASE("codegen: an arithmetic result column a double carries is not reported") {
    REQUIRE(generateFull("SELECT 1 + 2;").warnings.empty());
    REQUIRE(generateFull("SELECT 1000000 * 1000000;").warnings.empty());
    REQUIRE(generateFull("SELECT 1.5 * 2;").warnings.empty());
    REQUIRE(generateFull("SELECT 9223372036854775807 % 2;").warnings.empty());
    // A remainder is smaller than the divisor, so a spelled-out divisor bounds it whatever the
    // dividend is.
    REQUIRE(generateFull("SELECT a % 2 FROM users;").warnings.empty());
    // An integer division never grows the dividend, so a spelled-out one bounds the quotient.
    REQUIRE(generateFull("SELECT 1000 / a FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT 99999999999999999999 + 1;").warnings.empty());
    // 2^53 itself is the largest magnitude a double still holds, so it is not reported and the
    // next integer up is.
    REQUIRE(generateFull("SELECT 9007199254740992 + 0;").warnings.empty());
    // A factor of zero answers zero however large the other side is.
    REQUIRE(generateFull("SELECT a * 0 FROM users;").warnings.empty());
    // A WHERE or an ORDER BY is not read back, so there is nothing to lose there.
    REQUIRE(generateFull("SELECT * FROM users WHERE a + 1 > 2;").warnings.empty());
    REQUIRE(generateFull("SELECT a FROM users ORDER BY a + 1;").warnings.empty());
}

// `+`, `-`, `*`, `/` and `%` answer a REAL as soon as an operand is one and a NULL as soon as an
// operand is one — checked over 1710 operand pairs against sqlite3 3.51, none of which answered an
// INTEGER — so such a column has no INTEGER to lose: a `double` carries a REAL as it is and the
// `as_optional` already generated carries the NULL. Reporting them would underline an `a * 1.0` in
// the playground and in Studio over a loss the SQL cannot produce.
TEST_CASE("codegen: an arithmetic result column with a REAL or a NULL operand is not reported") {
    REQUIRE(generateFull("SELECT a + 1.5 FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT 1.5 - a FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a * 1e300 FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a / 1.5 FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a % 1.5 FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT NULL + a FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a - NULL FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a * NULL FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a / NULL FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT a % NULL FROM users;").warnings.empty());
    // A REAL or a NULL reaches the outer operator through the inner one the same way.
    REQUIRE(generateFull("SELECT (a + 1.5) * 9223372036854775807 FROM users;").warnings.empty());
}

// The first integers a `double` no longer holds, which a bound carried in a `double` rounded back
// down into range and stayed quiet about: `static_cast<double>(9007199254740993)` is
// 9007199254740992.0, and `9007199254740992.0 + 1.0` is 9007199254740992.0 as well. sqlite3 3.51
// answers all four of these with an INTEGER — 9007199254740993, 9007199254740993, 9007199254740993
// and -9007199254740994 — and the generated column reads the first three back as
// 9007199254740992.
TEST_CASE("codegen: an arithmetic result column is reported at the first integer past 2^53") {
    REQUIRE(generateFull("SELECT 9007199254740993 + 0;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 25},
                               1}});
    REQUIRE(generateFull("SELECT 9007199254740992 + 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 25},
                               1}});
    REQUIRE(generateFull("SELECT 4503599627370496 * 2 + 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 29},
                               1}});
    // `~` casts its operand to an INTEGER first, so a REAL operand is not carried through it the
    // way it is through the arithmetic operators: this one answers the INTEGER -9007199254740995.
    REQUIRE(generateFull("SELECT 1 + ~9007199254740994.0;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    // A magnitude past 2^53 is reported even when both operands are literals.
    REQUIRE(generateFull("SELECT 9223372036854775807 + 0;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 28},
                               1}});
    REQUIRE(generateFull("SELECT 100000000 * 100000000;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `*` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 18},
                               1}});
}

// A unary plus is the identity SQLite treats it as, so a statement carrying one is generated
// rather than rejected — `sqlite2orm -e 'SELECT +a;'` used to exit 1 on `unary plus (+expr) is
// not supported in sqlite_orm` — and it is generated as the statement over the bare operand.
// sqlite3 3.51 over `users(a INTEGER)` holding 7 answers `+a`, `+a + 1`, `1 + +a` and `+upper(a)`
// with 7, 8, 8 and 7.
TEST_CASE("codegen: a statement with a unary plus generates what the bare operand generates") {
    REQUIRE(generate("SELECT +a FROM users;") == "auto rows = storage.select(&Users::a);");
    REQUIRE(generate("SELECT a FROM users;") == "auto rows = storage.select(&Users::a);");
    REQUIRE(generate("SELECT +a + 1 FROM users;") == "auto rows = storage.select(as_optional(c(&Users::a) + 1));");
    REQUIRE(generate("SELECT a + 1 FROM users;") == "auto rows = storage.select(as_optional(c(&Users::a) + 1));");
    REQUIRE(generate("SELECT 1 + +a FROM users;") == "auto rows = storage.select(as_optional(c(1) + &Users::a));");
    REQUIRE(generate("SELECT 1 + a FROM users;") == "auto rows = storage.select(as_optional(c(1) + &Users::a));");
    REQUIRE(generate("SELECT +upper(a) FROM users;") == "auto rows = storage.select(as_optional(upper(&Users::a)));");
    REQUIRE(generate("SELECT upper(a) FROM users;") == "auto rows = storage.select(as_optional(upper(&Users::a)));");
    // A plus over a plus is the same identity twice, and so is one over a parenthesised operand.
    REQUIRE(generate("SELECT + +a FROM users;") == "auto rows = storage.select(&Users::a);");
    REQUIRE(generate("SELECT +(a) FROM users;") == "auto rows = storage.select(&Users::a);");
    // Every clause holds an expression, and the plus is dropped in each of them the same way.
    REQUIRE(generate("SELECT a FROM users WHERE +a ORDER BY +a LIMIT +1;") ==
            "auto rows = storage.select(&Users::a, where(&Users::a), order_by(&Users::a), limit(1));");
}

// Dropping the plus is not enough on its own: what the generation around it asks of its operand
// has to reach that operand too. `operator!` is the one sqlite_orm operator that keeps the `c(...)`
// its operand carries, and the walk that collects a statement's tables stops at such a wrapper, so
// a column under a NOT is generated as `column<T>(&T::a)` instead — a request the plus used to
// reset on its way down, which put `not c(&Users::a)` back and ran the select with no FROM clause
// at all (`SQL logic error`, the very bug #49 fixed). Read back in "runtime: a unary plus under a
// NOT keeps the column form the table walk reads".
TEST_CASE("codegen: a unary plus passes on what the generation around it asks of its operand") {
    REQUIRE(generate("SELECT NOT a FROM users;") ==
            "auto rows = storage.select(as_optional(not column<Users>(&Users::a)));");
    REQUIRE(generate("SELECT NOT +a FROM users;") ==
            "auto rows = storage.select(as_optional(not column<Users>(&Users::a)));");
    REQUIRE(generate("SELECT NOT +(a) FROM users;") ==
            "auto rows = storage.select(as_optional(not column<Users>(&Users::a)));");
    REQUIRE(generate("SELECT NOT + +a FROM users;") ==
            "auto rows = storage.select(as_optional(not column<Users>(&Users::a)));");
    REQUIRE(generate("SELECT * FROM users WHERE NOT +a;") ==
            "auto rows = storage.get_all<Users>(where(not column<Users>(&Users::a)));");
    // A column that names a SELECT alias is generated as `get<Alias>()` whatever is asked for, and
    // the plus is transparent for that answer as well.
    REQUIRE(generate("SELECT a AS i FROM users WHERE NOT +i;") ==
            "auto rows = storage.select(as<colalias_i>(&Users::a), where(not c(get<colalias_i>())));");
}

// SQLite's parser drops a unary plus before it reads the sign above it, so the plus does not break
// a chain of signs: sqlite3 3.51 answers `SELECT -+1` with the INTEGER -1 and `typeof(-+1)` with
// `integer`, where the `0 - expr` subtraction the generator falls back to would read the row back
// through a double. A COLLATE does break it — `SELECT -+(0x8000000000000000 COLLATE BINARY)` is
// the negation 9.22337203685478e+18 SQLite computes, not a literal it refuses — so only the
// pluses are stepped through.
TEST_CASE("codegen: a sign over a unary plus is folded the way SQLite folds it") {
    REQUIRE(generate("SELECT -1 FROM users;") == "auto rows = storage.select(-1, from<Users>());");
    REQUIRE(generate("SELECT -+1 FROM users;") == "auto rows = storage.select(-1, from<Users>());");
    REQUIRE(generate("SELECT - + + 1 FROM users;") == "auto rows = storage.select(-1, from<Users>());");
    REQUIRE(generate("SELECT -+1.5 FROM users;") == "auto rows = storage.select(-1.5, from<Users>());");
    REQUIRE(generate("SELECT -+0x10 FROM users;") == "auto rows = storage.select(-0x10, from<Users>());");
    REQUIRE(generate("SELECT -+2147483648 FROM users;") == "auto rows = storage.select(-2147483648, from<Users>());");
    REQUIRE(generate("SELECT -+9223372036854775807 FROM users;") ==
            "auto rows = storage.select(-9223372036854775807, from<Users>());");
    // A COLLATE under the plus stops the fold, exactly as it stops it without one.
    REQUIRE(generate("SELECT -+(1 COLLATE BINARY) FROM users;") ==
            "auto rows = storage.select((c(0) - c(1)), from<Users>());");
    REQUIRE(generate("SELECT -(1 COLLATE BINARY) FROM users;") ==
            "auto rows = storage.select((c(0) - c(1)), from<Users>());");
}

// The one thing a unary plus carries that its operand does not: SQLite applies the affinity of a
// column to the other side of a comparison, and `+a` is not a column reference, so the comparison
// runs without it. Over `t(a TEXT)` holding '1', sqlite3 3.51 answers `a = 1` with 1 and `+a = 1`
// with 0; the same pair of answers comes out of `<`, `<>` and the other comparisons, and a table
// qualifier changes nothing — `+t.a = 1` is 0 as well. sqlite_orm has no form that takes an
// affinity away, so the generated comparison is the plus-less one and the loss is reported.
TEST_CASE("codegen: a compared unary plus reports the column affinity it takes away") {
    REQUIRE(generateFull("SELECT * FROM users WHERE +a = 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 27},
                               1}});
    // Both operands are read for their affinity, and both are reported, in the order written.
    REQUIRE(generateFull("SELECT * FROM users WHERE +a <> +b;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 27},
                               1},
                CodegenWarning{"unary plus over column `b` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 33},
                               1}});
    // The IS family compares with the affinity too: sqlite3 3.51 answers `a IS 1` with 1 and
    // `+a IS 1` with 0, and `a IS DISTINCT FROM 1` with 0 and `+a IS DISTINCT FROM 1` with 1.
    REQUIRE(generateFull("SELECT * FROM users WHERE +a IS 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 27},
                               1}});
    REQUIRE(generateFull("SELECT * FROM users WHERE 1 IS DISTINCT FROM +a;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 46},
                               1}});
    // A table qualifier is a column reference all the same, and the affinity it loses is the
    // same one: sqlite3 3.51 answers `+t.a = 1` the way it answers `+a = 1`.
    REQUIRE(generateFull("SELECT * FROM users WHERE +users.a >= 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 27},
                               1}});
    // This anchor is one of the three that write their length inline instead of measuring it from
    // source text (see `underlineLengthOf`): the plus is a single ASCII character, which is one
    // character in either count. What the tokenizer hands it is not ASCII-only, though, so the
    // column it is anchored at is in characters — sqlite3 3.51 takes the comment below and answers
    // the two comparisons 1 and 0 all the same — and the inline 1 still underlines just the plus.
    REQUIRE(generateFull("/* «üü» */ SELECT * FROM users WHERE +a = 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 38},
                               1}});
    // A COLLATE keeps the affinity of the column under it — sqlite3 3.51 answers
    // `(a COLLATE BINARY) = 1` the way it answers `a = 1` — and a plus over one takes it away
    // just the same, so the column under both is the one reported.
    REQUIRE(generateFull("SELECT * FROM users WHERE +(a COLLATE BINARY) > 1;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"COLLATE BINARY on expressions is not directly supported in sqlite_orm "
                               "codegen"},
                CodegenWarning{"unary plus over column `a` is dropped: it takes the column's affinity "
                               "out of the comparison, and sqlite_orm has no form that does. Where that "
                               "affinity carries — a TEXT column `t` holding '1' — SQLite answers "
                               "`t = 1` with 1 and `+t = 1` with 0, while the generated comparison is "
                               "the one without the plus either way. Whether this column is one of "
                               "those depends on the affinity it was declared with, which is not read "
                               "here",
                               SourceLocation{1, 27},
                               1}});
}

// Only a comparison against a column reference reads an affinity, so a plus anywhere else is
// dropped without changing an answer and is not reported. sqlite3 3.51 over `t(a TEXT)` holding
// '1' answers `a + 1 = 2` and `+a + 1 = 2` with 1, `(a || '') = 1` and `(+a || '') = 1` with 0,
// `a = +1` and `a = 1` with 1, and `a LIKE 1` and `+a LIKE 1` with 1 — LIKE, GLOB and MATCH apply
// no column affinity at all. Two slots that do read one are silent all the same: the BETWEEN and
// IN branches build their result without any codegen warning (card 1867000382920590460), and so
// `+a BETWEEN 1 AND 2` and `+a IN (1, 2)` are generated plus-less and unreported although sqlite3
// answers them 0 where the plus-less form answers 1.
TEST_CASE("codegen: a unary plus that costs no affinity is not reported") {
    REQUIRE(generateFull("SELECT +a FROM users;").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +a + 1 = 2;").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE a = +1;").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +1 = 1;").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +upper(a) = 'A';").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +a LIKE 'x';").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +a GLOB 'x';").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +a BETWEEN 1 AND 2;").warnings.empty());
    REQUIRE(generateFull("SELECT * FROM users WHERE +a IN (1, 2);").warnings.empty());
}

// A select that hands sqlite_orm no `from<...>()` gets the FROM sqlite_orm builds out of every
// recordset its arguments name, and the tables of a subquery in the WHERE are named as plainly as
// the outer ones: `SELECT Title FROM Album WHERE ArtistId IN (SELECT ArtistId FROM Artist ...)`
// came out as `FROM "Album", "Artist"`, a cartesian product the SQL never asked for (card
// 1868205864612005383). The sources are spelled out whenever what the arguments name reaches past
// them, and left implicit whenever it does not, so the form only changes where it has to.
TEST_CASE("codegen: a subquery in WHERE pins the outer FROM down") {
    REQUIRE(generate("SELECT id FROM users WHERE id IN (SELECT id FROM orders);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(in(&Users::id, select(&Orders::id))));");
}

// `limit(...)` closes the subquery after its `order_by(...)`: sqlite_orm refuses to compile the
// clauses in any other order (static_assert on the canonical FROM, JOINs, WHERE, GROUP BY, WINDOW,
// ORDER BY, LIMIT order).
TEST_CASE("codegen: a subquery with LIMIT keeps it after ORDER BY") {
    REQUIRE(generate("SELECT name FROM users WHERE id IN (SELECT uid FROM orders ORDER BY id LIMIT 1);") ==
            "auto rows = storage.select(&Users::name, from<Users>(), where(in(&Users::id, select(&Orders::uid, "
            "order_by(&Orders::id), limit(1)))));");
    REQUIRE(generate("SELECT name FROM users WHERE id IN (SELECT uid FROM orders ORDER BY id LIMIT 2 OFFSET 1);") ==
            "auto rows = storage.select(&Users::name, from<Users>(), where(in(&Users::id, select(&Orders::uid, "
            "order_by(&Orders::id), limit(2, offset(1))))));");
}

TEST_CASE("codegen: a subquery over the outer table leaves the FROM implicit") {
    REQUIRE(generate("SELECT id FROM users WHERE id IN (SELECT id FROM users);") ==
            "auto rows = storage.select(&Users::id, where(in(&Users::id, select(&Users::id))));");
}

// A correlated subquery reaches out to the enclosing table, so the subquery needs its own FROM as
// badly as the outer select does: without one, `EXISTS (SELECT 1 FROM Album WHERE Album.AlbumId =
// Track.AlbumId)` becomes an EXISTS over `FROM "Album", "Track"`, which answers the same for every
// row it is asked about.
TEST_CASE("codegen: a correlated EXISTS subquery pins both FROM clauses down") {
    REQUIRE(generate("SELECT name FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE orders.uid = users.id);") ==
            "auto rows = storage.select(&Users::name, from<Users>(), where(exists(select(1, from<Orders>(), "
            "where(c(&Orders::uid) == &Users::id)))));");
}

// SQLite resolves a name that names no table in the innermost query whose FROM declares it, so a
// name the subquery's own FROM does not declare is a correlated reference to the enclosing query,
// and it is written the way that query writes it: `TId = Id` under `FROM u` used to come out
// `&U::Id`, a field `U` does not declare. sqlite3 3.51 reads `Id` of the row of `t` at hand — the
// values are pinned in "runtime: a correlated name the subquery's FROM does not declare reads the
// enclosing row".
TEST_CASE("codegen: a name the subquery's FROM does not declare is a correlated reference to the enclosing query") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                               "CREATE TABLE u (uid INTEGER, \"TId\" INTEGER, Name TEXT); "
                               "CREATE TABLE v (vid INTEGER, vt INTEGER); ";
    REQUIRE(generateLastOfBatch(schema + "UPDATE t SET Name = (SELECT uid FROM u WHERE TId = Id);").code ==
            "storage.update_all(set(c(&T::Name) = select(&U::uid, from<U>(), where(c(&U::TId) == &T::Id))));");
    REQUIRE(generateLastOfBatch(schema + "DELETE FROM t WHERE NOT EXISTS (SELECT 1 FROM u WHERE TId = Id);").code ==
            "storage.remove_all<T>(where(not (exists(select(1, from<U>(), where(c(&U::TId) == &T::Id))))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t WHERE EXISTS (SELECT 1 FROM u WHERE TId = Id);").code ==
            "auto rows = storage.select(&T::Name, from<T>(), where(exists(select(1, from<U>(), "
            "where(c(&U::TId) == &T::Id)))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT Name, (SELECT uid FROM u WHERE TId = Id) FROM t;").code ==
            "auto rows = storage.select(columns(&T::Name, select(&U::uid, from<U>(), where(c(&U::TId) == &T::Id))), "
            "from<T>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t WHERE Id IN (SELECT TId FROM u WHERE uid > Id);").code ==
            "auto rows = storage.select(&T::Name, from<T>(), where(in(&T::Id, select(&U::TId, from<U>(), "
            "where(c(&U::uid) > &T::Id)))));");

    // An aliased enclosing source answers to its alias, as any name of that query does.
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t a WHERE EXISTS (SELECT 1 FROM u WHERE TId = Id);").code ==
            "auto rows = storage.select(alias_column<alias_a<T>>(&T::Name), from<alias_a<T>>(), "
            "where(exists(select(1, from<U>(), where(c(&U::TId) == alias_column<alias_a<T>>(&T::Id))))));");

    // Two levels down, each name resolves in the nearest query declaring it: `uid` in `u`, `Id` in `t`.
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t WHERE EXISTS (SELECT 1 FROM u WHERE EXISTS "
                                         "(SELECT 1 FROM v WHERE vid = uid AND TId = Id));")
                .code == "auto rows = storage.select(&T::Name, from<T>(), where(exists(select(1, from<U>(), "
                         "where(exists(select(1, from<V>(), where(c(&V::vid) == &U::uid and c(&U::TId) == "
                         "&T::Id))))))));");

    // A name both queries declare is the subquery's own: `Name` here is `u.Name`.
    REQUIRE(
        generateLastOfBatch(schema + "SELECT Name FROM t WHERE EXISTS (SELECT 1 FROM u WHERE TId = Id AND Name = 'x');")
            .code == "auto rows = storage.select(&T::Name, from<T>(), where(exists(select(1, from<U>(), "
                     "where(c(&U::TId) == &T::Id and c(&U::Name) == \"x\")))));");

    // An enclosing query over a CTE: no table declares the CTE's columns, but no other query around
    // the subquery declares `Id`, so the CTE is where SQLite resolves it.
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (SELECT Id FROM t) SELECT Id FROM c WHERE EXISTS "
                                         "(SELECT 1 FROM u WHERE TId = Id);")
                .code == "using namespace sqlite_orm::literals;\n"
                         "using cte_0 = decltype(1_ctealias);\n"
                         "auto rows = storage.with(cte<cte_0>().as(select(&T::Id)), select(column<cte_0>(&T::Id), "
                         "from<cte_0>(), where(exists(select(1, from<U>(), where(c(&U::TId) == "
                         "column<cte_0>(&T::Id)))))));");
}

// SQLite resolves a name the subquery's FROM does not declare against the subquery's own result
// aliases before any enclosing query, everywhere but in the result list itself, and reads the
// aliased expression in its place: sqlite3 3.51 compares `uid` in `WHERE Id > 150` and orders by
// `uid`. Read as a correlated `&T::Id`, those compiled and returned other rows; the values are
// pinned in "runtime: a subquery's own result alias answers for a name before the enclosing row".
TEST_CASE("codegen: a subquery's own result alias answers for a name before the enclosing query") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                               "CREATE TABLE u (uid INTEGER, \"TId\" INTEGER); ";
    REQUIRE(generateLastOfBatch(schema + "SELECT (SELECT uid AS Id FROM u WHERE Id > 150) FROM t;").code ==
            "auto rows = storage.select(select(&U::uid, where(c(&U::uid) > 150)), from<T>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT (SELECT uid AS Id FROM u ORDER BY Id DESC) FROM t;").code ==
            "auto rows = storage.select(select(&U::uid, order_by(&U::uid).desc()), from<T>());");

    // The ORDER BY, the LIMIT and the OFFSET of a subquery see no enclosing query: sqlite3 3.51
    // rejects `ORDER BY Id` and `OFFSET Id` here with "no such column: Id", so they are not written
    // as the enclosing `&T::Id` — which would compile, and fail in SQLite only once prepared. The
    // result list does see it, but `ORDER BY Id` naming the alias of `uid + Id` has no spelling
    // outside the alias, since the text `"t"."Id"` in the ORDER BY is rejected all the same.
    REQUIRE(generateLastOfBatch(schema + "SELECT (SELECT uid FROM u ORDER BY Id) FROM t;").code ==
            "auto rows = storage.select(select(&U::uid, order_by(&U::Id)), from<T>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT (SELECT uid FROM u LIMIT 1 OFFSET Id) FROM t;").code ==
            "auto rows = storage.select(select(&U::uid, limit(1, offset(&U::Id))), from<T>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT (SELECT uid + Id AS Id FROM u ORDER BY Id DESC) FROM t;").code ==
            "auto rows = storage.select(as_optional(select(c(&U::uid) + &T::Id, from<U>(), "
            "order_by(c(&U::uid) + &U::Id).desc())), from<T>());");
    // A subquery in the ORDER BY of the outermost query still reads that query's row.
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t ORDER BY (SELECT uid FROM u WHERE TId = Id);").code ==
            "auto rows = storage.select(&T::Name, from<T>(), order_by(select(&U::uid, from<U>(), "
            "where(c(&U::TId) == &T::Id))));");

    // A column the FROM declares comes before an alias of the same name: `TId` is `u.TId`.
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t WHERE EXISTS (SELECT uid AS TId FROM u WHERE TId = Id);")
                .code == "auto rows = storage.select(&T::Name, from<T>(), where(exists(select(&U::uid, from<U>(), "
                         "where(c(&U::TId) == &T::Id)))));");
}

TEST_CASE("codegen: a scalar subquery result column pins the outer FROM down") {
    REQUIRE(generate("SELECT id, (SELECT COUNT(*) FROM orders) FROM users;") ==
            "auto rows = storage.select(columns(&Users::id, select(count<Orders>())), from<Users>());");
}

TEST_CASE("codegen: a subquery in ORDER BY pins the outer FROM down") {
    REQUIRE(generate("SELECT id FROM users ORDER BY (SELECT COUNT(*) FROM orders);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), order_by(select(count<Orders>())));");
}

// The FROM names only the sources sqlite_orm has to infer. A joined table arrives through its own
// `join<T>(...)` clause, and naming it twice would join it to itself.
TEST_CASE("codegen: a subquery next to a JOIN names only the inferred source") {
    REQUIRE(generate("SELECT users.name FROM users JOIN orders ON users.id = orders.uid "
                     "WHERE users.id IN (SELECT uid FROM payments);") ==
            "auto rows = storage.select(&Users::name, from<Users>(), join<Orders>(on(c(&Users::id) == "
            "&Orders::uid)), where(in(&Users::id, select(&Payments::uid))));");
}

TEST_CASE("codegen: an aliased source is named by its alias") {
    REQUIRE(generate("SELECT u.name FROM users u WHERE u.id IN (SELECT uid FROM orders);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(in(alias_column<alias_a<Users>>(&Users::id), select(&Orders::uid))));");
}

// `storage.get_all<T>()` reads its row type off its own template argument, so nothing a subquery
// names can widen it and it stays as it was. The two `storage.select(...)` variants of the same
// statement are built the way every other select is, and do carry the FROM.
TEST_CASE("codegen: a star select carries the FROM only in its select(...) variants") {
    const std::string trailing = "where(in(&Users::id, select(&Orders::uid)))";
    const std::string codeGetAll = "auto rows = storage.get_all<Users>(" + trailing + ");";
    const std::string codeSelectObject =
        "auto rows = storage.select(object<Users>(), from<Users>(), " + trailing + ");";
    const std::string codeSelectAsterisk =
        "auto rows = storage.select(asterisk<Users>(), from<Users>(), " + trailing + ");";
    const DecisionPoint apiLevel{
        1,
        "api_level",
        "get_all",
        codeGetAll,
        {Option{"get_all", codeGetAll, "get_all<T>(...) returns full row objects"},
         Option{"select_object", codeSelectObject, "select(object<T>(), ...) returns std::tuple of columns"},
         Option{"select_asterisk", codeSelectAsterisk, "select(asterisk<T>(), ...) returns full row objects"}}};
    REQUIRE(generateFull("SELECT * FROM users WHERE id IN (SELECT uid FROM orders);") ==
            CodeGenResult{codeGetAll,
                          {apiLevel, columnRefStyleDp(2, "&Users::id"), columnRefStyleDp(3, "&Orders::uid")},
                          {}});
}

// A `*` is read back as a row of the type `asterisk<T>()` names, and an aliased source is not
// named by it (card 1868205961584313865): the star reads the plain struct, and so do the columns of
// that source (card 476). The FROM is then the plain table, and pinned like that of any other
// select: left implicit, the subquery's table came in as a second source.
TEST_CASE("codegen: a star over an aliased source pins its FROM to the plain table") {
    auto result = generateFull("SELECT * FROM users u WHERE id IN (SELECT uid FROM orders);");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(where(in(&Users::id, select(&Orders::uid))));");
    REQUIRE(result.decisionPoints.at(0).options.at(2).code ==
            "auto rows = storage.select(asterisk<Users>(), from<Users>(), where(in(&Users::id, "
            "select(&Orders::uid))));");
}

// Left implicit, the FROM of the subquery took the alias and the enclosing `users` in —
// `FROM "posts", "posts" "a", "users"` — and the correlation with the outer row was lost: over
// users 1 and 2 and posts of user 1 alone it answered both users where SQLite answers one.
TEST_CASE("codegen: a star subquery over an aliased source pins its FROM to the plain table") {
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT * FROM orders o WHERE o.uid = users.id);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(asterisk<Orders>(), "
            "from<Orders>(), where(c(&Orders::uid) == &Users::id)))));");
}

TEST_CASE("codegen: a star subquery pins its FROM down like any other") {
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT * FROM orders WHERE orders.uid = users.id);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(asterisk<Orders>(), "
            "from<Orders>(), where(c(&Orders::uid) == &Users::id)))));");
}

// Every column of an aliased source now names the alias, whether or not the SQL wrote it out
// (card 1868205961584313865), so nothing of this select names the base struct any more and the
// FROM can be spelled out over the alias. That is what the widening case needed to be pinned down
// here: left implicit, the FROM took the table of the subquery in as a second source.
TEST_CASE("codegen: an aliased source with a subquery names its alias in the FROM") {
    REQUIRE(generate("SELECT name FROM users u WHERE id IN (SELECT uid FROM orders);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(in(alias_column<alias_a<Users>>(&Users::id), select(&Orders::uid))));");
    REQUIRE(generate("SELECT name FROM users u WHERE u.id IN (SELECT uid FROM orders);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(in(alias_column<alias_a<Users>>(&Users::id), select(&Orders::uid))));");
}

// A select reading a CTE answers for its sources the same way: `from<cte_0>()` names one, and left
// implicit the FROM took the table of the subquery in as a second source — four rows of a product
// where SQLite answers two, checked by running both.
TEST_CASE("codegen: a select over a CTE with a subquery names the CTE in its FROM") {
    REQUIRE(generate("WITH recent AS (SELECT id, name FROM users) "
                     "SELECT name FROM recent WHERE id IN (SELECT orders.uid FROM orders);") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
            "select(column<cte_0>(&Users::name), from<cte_0>(), where(in(column<cte_0>(&Users::id), "
            "select(&Orders::uid)))));");
}

// A CTE joined by a comma gets no `cross_join<cte_0>()` clause of its own: it is one more source of
// the FROM, which then names both it and the outer table.
TEST_CASE("codegen: a subquery next to a CTE cross join names both sources in its FROM") {
    REQUIRE(generate("WITH c AS (SELECT id FROM users) "
                     "SELECT users.name FROM users, c WHERE users.id IN (SELECT uid FROM orders);") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), select(&Users::name, "
            "from<Users, cte_0>(), where(in(&Users::id, select(&Orders::uid)))));");
}

// A CTE joined with an ON clause does not stand in for the outer table, so the FROM still names it:
// left implicit, the table of the subquery came in as a second source, a cartesian product the SQL
// never asked for.
TEST_CASE("codegen: a subquery next to a CTE join names the outer table in its FROM") {
    REQUIRE(generate("WITH c AS (SELECT id FROM users) "
                     "SELECT users.name FROM users JOIN c ON c.id = users.id "
                     "WHERE users.id IN (SELECT uid FROM orders);") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), select(&Users::name, from<Users>(), "
            "join<cte_0>(on(column<cte_0>(&Users::id) == &Users::id)), where(in(&Users::id, select(&Orders::uid)))));");
}

// A column the SQL leaves unqualified belongs to the FROM source all the same, and an aliased
// source answers to its alias only: written as `&T::x`, the column names the plain table, which
// sqlite_orm then puts in the FROM it infers next to the alias — `SELECT "Album"."Title" FROM
// "Album", "Album" "a" LEFT JOIN …`, a cartesian product the SQL never asked for (card
// 1868205961584313865). The form is the one a column the SQL qualified with that alias takes.
TEST_CASE("codegen: an unqualified column of an aliased source is generated through the alias") {
    REQUIRE(generate("SELECT name FROM users u;") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name));");
}

TEST_CASE("codegen: an unqualified column of an aliased source in WHERE and ORDER BY") {
    REQUIRE(generate("SELECT name FROM users u WHERE id > 5 ORDER BY id;") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
            "where(c(alias_column<alias_a<Users>>(&Users::id)) > 5), "
            "order_by(alias_column<alias_a<Users>>(&Users::id)));");
}

TEST_CASE("codegen: an unqualified column of an aliased source C++20 style") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT name FROM users u", pol);
    REQUIRE(result.code == "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                           "auto rows = storage.select(u->*&Users::name);");
}

// The card's LEFT JOIN: the result column is the one source the SQL never names, and only the
// alias keeps the join two tables wide.
TEST_CASE("codegen: an unqualified column of the left source of a LEFT JOIN") {
    REQUIRE(generate("SELECT name FROM users a LEFT JOIN orders b ON a.id = b.id WHERE b.id IS NULL "
                     "ORDER BY a.id;") == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
                                          "left_join<alias_b<Orders>>(on(alias_column<alias_a<Users>>(&Users::id) == "
                                          "alias_column<alias_b<Orders>>(&Orders::id))), "
                                          "where(is_null(alias_column<alias_b<Orders>>(&Orders::id))), "
                                          "order_by(alias_column<alias_a<Users>>(&Users::id)));");
}

// A source with no alias is still read from the plain struct: nothing about it is aliased, and the
// FROM sqlite_orm infers names it exactly once.
TEST_CASE("codegen: an unqualified column of an unaliased source keeps the member pointer") {
    REQUIRE(generate("SELECT name FROM users;") == "auto rows = storage.select(&Users::name);");
    REQUIRE(generate("SELECT name FROM users JOIN orders ON users.id = orders.id;") ==
            "auto rows = storage.select(&Users::name, join<Orders>(on(c(&Users::id) == &Orders::id)));");
}

// `count<alias_a<T>>()` names no table in the FROM sqlite_orm infers — `count<T>()` names the
// plain table, the one the alias replaced — so the sources are written out for it.
TEST_CASE("codegen: COUNT(*) over an aliased source names the source") {
    REQUIRE(generate("SELECT COUNT(*) FROM users u;") ==
            "auto rows = storage.select(count<alias_a<Users>>(), from<alias_a<Users>>());");
    REQUIRE(generate("SELECT COUNT(*) FROM users u WHERE id > 5;") ==
            "auto rows = storage.select(count<alias_a<Users>>(), from<alias_a<Users>>(), "
            "where(c(alias_column<alias_a<Users>>(&Users::id)) > 5));");
}

TEST_CASE("codegen: COUNT(*) over an unaliased source keeps the table type") {
    REQUIRE(generate("SELECT COUNT(*) FROM users;") == "auto rows = storage.select(count<Users>());");
}

// A comma or CROSS JOIN list of aliased sources cannot go through `cross_join<alias_b<T>>()`:
// sqlite_orm writes that out as a plain `CROSS JOIN "users"`, the alias only being serialized for
// a join that carries an ON. The sources are named instead, which is the same FROM in the same
// order — `FROM "users" "a", "users" "b"`.
TEST_CASE("codegen: a self-join over a comma names both sources") {
    REQUIRE(generate("SELECT a.name, b.name FROM users a, users b") ==
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::name), "
            "alias_column<alias_b<Users>>(&Users::name)), from<alias_a<Users>, alias_b<Users>>());");
}

TEST_CASE("codegen: a CROSS JOIN over aliased sources names both sources") {
    REQUIRE(generate("SELECT a.name FROM users a CROSS JOIN orders b WHERE a.id = b.id;") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
            "from<alias_a<Users>, alias_b<Orders>>(), "
            "where(alias_column<alias_a<Users>>(&Users::id) == alias_column<alias_b<Orders>>(&Orders::id)));");
}

TEST_CASE("codegen: a comma join of unaliased sources keeps cross_join") {
    REQUIRE(generate("SELECT users.name FROM users, orders") ==
            "auto rows = storage.select(&Users::name, cross_join<Orders>());");
}

// One aliased source among plain ones is still a source of its own, and the list names each of
// them the way the SQL wrote it.
TEST_CASE("codegen: a comma join names a plain source next to an aliased one") {
    REQUIRE(generate("SELECT a.name FROM users a, orders") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>, Orders>());");
}

// A self-join of an aliased source and a plain one reads the table twice, and the bare table name
// qualifies the plain source only. The name used to reach the alias as well, so `t.ID` came out as
// a column of `alias_a<T>`, the ON compared the alias with itself and the join answered every pair
// of rows. Rows checked in "runtime: a self-join of an aliased and a plain source returns SQLite's
// rows".
TEST_CASE("codegen: a self-join of an aliased and a plain source keeps the plain one") {
    REQUIRE(generateLastOfBatch("CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                                "SELECT t.ID, x.NAME FROM t AS x JOIN t ON x.ID=t.ID;")
                .code == "auto rows = storage.select(columns(&T::Id, alias_column<alias_a<T>>(&T::Name)), "
                         "join<T>(on(alias_column<alias_a<T>>(&T::Id) == &T::Id)));");
    REQUIRE(
        generate("SELECT a FROM users WHERE a IN (SELECT users.a FROM users AS x JOIN users ON x.a = users.a + 1)") ==
        "auto rows = storage.select(&Users::a, from<Users>(), where(in(&Users::a, select(&Users::a, "
        "join<Users>(on(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1))))));");
}

// The other way round: a plain source with an aliased one joined to it. For every join sqlite_orm
// drops the first collected table of the same name from the FROM it infers, and `("users", "")`
// goes before `("users", "a")`, so `join<alias_a<Users>>` took the plain source away and the
// select threw `SQL logic error` (card 524). The FROM is named instead; over a comma the whole
// run is named, as it was before. Rows checked in "runtime:
// a self-join of a plain and an aliased source returns SQLite's rows".
TEST_CASE("codegen: a self-join of a plain and an aliased source names the plain one") {
    REQUIRE(generate("SELECT users.a FROM users JOIN users AS x ON x.a = users.a + 1 ORDER BY users.a") ==
            "auto rows = storage.select(&Users::a, from<Users>(), "
            "join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1)), "
            "order_by(&Users::a));");
    REQUIRE(generate("SELECT users.a FROM users, users x WHERE x.a = users.a + 1") ==
            "auto rows = storage.select(&Users::a, from<Users, alias_a<Users>>(), "
            "where(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1));");
}

// Two aliased sources of one table joined to each other. sqlite_orm erases the first collected
// `t` for every join of it, which is the plain one a USING column names or else the leading alias:
// `FROM t AS x JOIN t AS z USING(Id)` came out as `FROM "t" "a", "t" "b" JOIN "t" "b"`, and every
// form below threw `SQL logic error` (card 643). The leading alias is named instead. Rows checked
// in "runtime: a self-join of two aliased sources returns SQLite's rows".
TEST_CASE("codegen: a self-join of two aliased sources names the leading one") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); ";
    REQUIRE(generateLastOfBatch(schema + "SELECT x.Id, z.Name FROM t AS x JOIN t AS z USING(Id);").code ==
            "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), "
            "from<alias_a<T>>(), join<alias_b<T>>(using_(&T::Id)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT x.Id, z.Name FROM t AS x JOIN t AS z ON z.Id = x.Id + 1;").code ==
            "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), "
            "from<alias_a<T>>(), join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == "
            "alias_column<alias_a<T>>(&T::Id) + 1)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t ON t.Id = x.Id + 1 JOIN t AS z USING(Id);")
                .code == "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
                         "join<T>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), "
                         "join<alias_b<T>>(using_(&T::Id)));");
    REQUIRE(
        generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t ON t.Id = x.Id + 1 JOIN t AS z ON z.Id = x.Id;")
            .code == "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
                     "join<T>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), "
                     "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT count(*) FROM t AS x JOIN t AS z USING(Id);").code ==
            "auto rows = storage.select(count<alias_a<T>>(), from<alias_a<T>>(), join<alias_b<T>>(using_(&T::Id)));");
}

// A bare `*` over a self-join answers the columns of every source. It came out as
// `get_all<T>(join<alias_b<T>>(...))`: the leading alias written as the plain table, and two columns
// of one source where SQLite answers four (card 658). The star is spelled out by column, each read
// through its source's alias, and USING or NATURAL leave out the columns they merge, as SQLite does.
// Rows checked in "runtime: a bare star over a self-join returns the columns of every source".
TEST_CASE("codegen: a bare star over a self-join spells out the columns of every source") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                               "CREATE TABLE u (uid INTEGER PRIMARY KEY, TId INTEGER); ";
    const auto result = generateLastOfBatch(schema + "SELECT * FROM t AS x JOIN t AS z ON z.Id = x.Id + 1;");
    REQUIRE(result.code ==
            "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
            "alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), from<alias_a<T>>(), "
            "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    REQUIRE(std::none_of(result.decisionPoints.begin(), result.decisionPoints.end(), [](const DecisionPoint& point) {
        return point.category == "api_level";
    }));
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t AS x, t AS z WHERE z.Id = x.Id + 1;").code ==
            "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
            "alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), from<alias_a<T>, alias_b<T>>(), "
            "where(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1));");
    REQUIRE(
        generateLastOfBatch(schema + "SELECT * FROM t AS x LEFT JOIN t AS z ON z.Id = x.Id + 1 ORDER BY x.Id;").code ==
        "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), "
        "alias_column<alias_a<T>>(&T::Name), alias_column<alias_b<T>>(&T::Id), "
        "alias_column<alias_b<T>>(&T::Name)), from<alias_a<T>>(), "
        "left_join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) "
        "+ 1)), order_by(alias_column<alias_a<T>>(&T::Id)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t AS x JOIN t AS z USING(Id);").code ==
            "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
            "alias_column<alias_b<T>>(&T::Name)), from<alias_a<T>>(), join<alias_b<T>>(using_(&T::Id)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t AS x NATURAL JOIN t AS z;").code ==
            "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name)), "
            "from<alias_a<T>>(), natural_join<alias_b<T>>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t JOIN t AS z ON z.Id = t.Id + 1;").code ==
            "auto rows = storage.select(columns(&T::Id, &T::Name, alias_column<alias_a<T>>(&T::Id), "
            "alias_column<alias_a<T>>(&T::Name)), from<T>(), join<alias_a<T>>(on(alias_column<alias_a<T>>(&T::Id) == "
            "c(&T::Id) + 1)));");
    REQUIRE(
        generateLastOfBatch(schema + "SELECT DISTINCT * FROM t AS x JOIN t AS z ON z.Name = x.Name;").code ==
        "auto rows = storage.select(distinct(columns(alias_column<alias_a<T>>(&T::Id), "
        "alias_column<alias_a<T>>(&T::Name), alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name))), "
        "from<alias_a<T>>(), join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Name) == "
        "alias_column<alias_a<T>>(&T::Name))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t AS x JOIN t AS z ON z.Id = x.Id + 1 JOIN u ON u.TId = x.Id;")
                .code == "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), "
                         "alias_column<alias_a<T>>(&T::Name), alias_column<alias_b<T>>(&T::Id), "
                         "alias_column<alias_b<T>>(&T::Name), &U::uid, &U::TId), from<alias_a<T>>(), "
                         "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) + "
                         "1)), join<U>(on(c(&U::TId) == alias_column<alias_a<T>>(&T::Id))));");
}

// A bare `*` over a join of different tables answers the columns of every source as well. It came
// out as `get_all<T>(join<U>(...))`, the two columns of `t` where SQLite answers five, with no word
// said (card 663). The star is spelled out by column, each read through its source's alias where it
// has one, and USING or NATURAL leave out the columns they merge. A source the batch does not
// declare keeps the star and warns. Rows checked in "runtime: a bare star over a join of different
// tables returns the columns of every source".
TEST_CASE("codegen: a bare star over a join of different tables spells out the columns of every source") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                               "CREATE TABLE u (uid INTEGER PRIMARY KEY, TId INTEGER, Name TEXT); ";
    const auto result = generateLastOfBatch(schema + "SELECT * FROM t JOIN u ON u.TId = t.Id;");
    REQUIRE(result.code == "auto rows = storage.select(columns(&T::Id, &T::Name, &U::uid, &U::TId, &U::Name), "
                           "join<U>(on(c(&U::TId) == &T::Id)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    REQUIRE(std::none_of(result.decisionPoints.begin(), result.decisionPoints.end(), [](const DecisionPoint& point) {
        return point.category == "api_level";
    }));
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t LEFT JOIN u ON u.TId = t.Id;").code ==
            "auto rows = storage.select(columns(&T::Id, &T::Name, &U::uid, &U::TId, &U::Name), "
            "left_join<U>(on(c(&U::TId) == &T::Id)));");
    REQUIRE(
        generateLastOfBatch(schema + "SELECT * FROM t AS x JOIN u AS y ON y.TId = x.Id;").code ==
        "auto rows = storage.select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
        "alias_column<alias_b<U>>(&U::uid), alias_column<alias_b<U>>(&U::TId), alias_column<alias_b<U>>(&U::Name)), "
        "join<alias_b<U>>(on(alias_column<alias_b<U>>(&U::TId) == alias_column<alias_a<T>>(&T::Id))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t JOIN u USING (Name);").code ==
            "auto rows = storage.select(columns(&T::Id, &T::Name, &U::uid, &U::TId), join<U>(using_(&U::Name)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t NATURAL JOIN u;").code ==
            "auto rows = storage.select(columns(&T::Id, &T::Name, &U::uid, &U::TId), natural_join<U>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT * FROM t, u WHERE u.TId = t.Id;").code ==
            "auto rows = storage.select(columns(&T::Id, &T::Name, &U::uid, &U::TId, &U::Name), cross_join<U>(), "
            "where(c(&U::TId) == &T::Id));");
    // The batch declares no `v`: the star stays and says so.
    const auto undeclared =
        generateLastOfBatch(schema + "SELECT * FROM t JOIN u ON u.TId = t.Id JOIN v ON v.k = t.Id;");
    REQUIRE(undeclared.code ==
            "auto rows = storage.get_all<T>(join<U>(on(c(&U::TId) == &T::Id)), join<V>(on(c(&V::k) == &T::Id)));");
    REQUIRE(undeclared.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 128}, 59)});
}

// An arm of a compound, or a subquery, spells out a bare `*` over a self-join the way the ordinary
// SELECT does. It kept `asterisk<T>()` with the leading alias written as the plain table: two
// columns where SQLite answers four, no warning, and beside a literal row of four the compound did
// not compile (card 658). Rows checked in "runtime: a bare star over a self-join in a compound arm
// or a subquery returns the columns of every source".
TEST_CASE("codegen: a bare star over a self-join in a compound arm or a subquery spells out every source") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                               "CREATE TABLE u (uid INTEGER PRIMARY KEY, TId INTEGER); ";
    const auto unionAll = generateLastOfBatch(schema + "SELECT * FROM t AS x JOIN t AS z ON z.Id = x.Id + 1 UNION ALL "
                                                       "SELECT * FROM t AS a JOIN t AS b ON b.Id = a.Id;");
    REQUIRE(
        unionAll.code ==
        "auto rows = storage.select(union_all(select(columns(alias_column<alias_a<T>>(&T::Id), "
        "alias_column<alias_a<T>>(&T::Name), alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), "
        "from<alias_a<T>>(), join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == "
        "alias_column<alias_a<T>>(&T::Id) + 1))), select(columns(alias_column<alias_a<T>>(&T::Id), "
        "alias_column<alias_a<T>>(&T::Name), alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), "
        "from<alias_a<T>>(), join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == "
        "alias_column<alias_a<T>>(&T::Id))))));");
    REQUIRE(unionAll.warnings == std::vector<CodegenWarning>{});
    const auto unionRow = generateLastOfBatch(
        schema + "SELECT * FROM t AS x JOIN t AS z ON z.Id = x.Id + 1 UNION SELECT 1, 'a', 2, 'b';");
    REQUIRE(
        unionRow.code ==
        "auto rows = storage.select(union_(select(columns(alias_column<alias_a<T>>(&T::Id), "
        "alias_column<alias_a<T>>(&T::Name), alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), "
        "from<alias_a<T>>(), join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == "
        "alias_column<alias_a<T>>(&T::Id) + 1))), select(columns(1, \"a\", 2, \"b\"))));");
    REQUIRE(unionRow.warnings == std::vector<CodegenWarning>{});
    const auto exists = generateLastOfBatch(schema + "SELECT Name FROM u JOIN t ON t.Id = u.TId WHERE EXISTS (SELECT * "
                                                     "FROM t AS a JOIN t AS b ON b.Id = a.Id + 1 WHERE a.Id = u.TId);");
    REQUIRE(exists.code ==
            "auto rows = storage.select(&T::Name, from<U>(), join<T>(on(c(&T::Id) == &U::TId)), "
            "where(exists(select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
            "alias_column<alias_b<T>>(&T::Id), alias_column<alias_b<T>>(&T::Name)), from<alias_a<T>>(), "
            "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), "
            "where(alias_column<alias_a<T>>(&T::Id) == &U::TId)))));");
    REQUIRE(exists.warnings == std::vector<CodegenWarning>{});
    // The batch declares no `v`: the arm keeps its star and says so.
    const auto undeclared = generateFull("SELECT * FROM v AS x JOIN v AS z ON z.k = x.k + 1 UNION ALL SELECT 1, 2;");
    REQUIRE(undeclared.code == "auto rows = storage.select(union_all(select(asterisk<V>(), from<V>(), "
                               "join<alias_b<V>>(on(alias_column<alias_b<V>>(&V::k) == c(&V::k) + 1))), "
                               "select(columns(1, 2))));");
    REQUIRE(undeclared.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 1}, 49)});
}

// A USING of several columns has no sqlite_orm form and is generated as the ON it stands for, each
// column read through the alias its source has. The columns used to be written as plain members of
// both structs: `FROM users AS x JOIN users USING(id, name)` came out as `on(c(&Users::id) ==
// c(&Users::id) and ...)`, comparing a row with itself, the alias of the leading source lost (card
// 648). The left column of each name is the leftmost source's that has it, as SQLite reads it. Rows
// checked in "runtime: a USING of several columns over a self-join returns SQLite's rows".
TEST_CASE("codegen: a USING of several columns compares each column through its source's alias") {
    const std::string schema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); ";
    REQUIRE(generateLastOfBatch(schema + "SELECT t.Name FROM t AS x JOIN t USING(Id, Name);").code ==
            "auto rows = storage.select(&T::Name, join<T>(on(alias_column<alias_a<T>>(&T::Id) == &T::Id and "
            "alias_column<alias_a<T>>(&T::Name) == &T::Name)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t AS z USING(Id, Name);").code ==
            "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
            "join<alias_b<T>>(on(alias_column<alias_a<T>>(&T::Id) == alias_column<alias_b<T>>(&T::Id) and "
            "alias_column<alias_a<T>>(&T::Name) == alias_column<alias_b<T>>(&T::Name))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT z.Name FROM t JOIN t AS z USING(Id, Name);").code ==
            "auto rows = storage.select(alias_column<alias_a<T>>(&T::Name), from<T>(), "
            "join<alias_a<T>>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) and "
            "c(&T::Name) == alias_column<alias_a<T>>(&T::Name))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT z.Name FROM t AS x LEFT JOIN t AS z USING(Id, Name);").code ==
            "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
            "left_join<alias_b<T>>(on(alias_column<alias_a<T>>(&T::Id) == alias_column<alias_b<T>>(&T::Id) and "
            "alias_column<alias_a<T>>(&T::Name) == alias_column<alias_b<T>>(&T::Name))));");
    // `y` comes between, but `x` is the leftmost source with `Id` and `Name`.
    REQUIRE(generateLastOfBatch(schema +
                                "SELECT z.Name FROM t AS x JOIN t AS y ON y.Id = x.Id + 1 JOIN t AS z USING(Id, Name);")
                .code == "auto rows = storage.select(alias_column<alias_c<T>>(&T::Name), from<alias_a<T>>(), "
                         "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) + "
                         "1)), join<alias_c<T>>(on(alias_column<alias_a<T>>(&T::Id) == "
                         "alias_column<alias_c<T>>(&T::Id) and alias_column<alias_a<T>>(&T::Name) == "
                         "alias_column<alias_c<T>>(&T::Name))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT Name FROM t WHERE Id IN (SELECT z.Id FROM t AS x JOIN t AS z "
                                         "USING(Id, Name) WHERE x.Id <> 2);")
                .code == "auto rows = storage.select(&T::Name, from<T>(), where(in(&T::Id, "
                         "select(alias_column<alias_b<T>>(&T::Id), from<alias_a<T>>(), "
                         "join<alias_b<T>>(on(alias_column<alias_a<T>>(&T::Id) == alias_column<alias_b<T>>(&T::Id) "
                         "and alias_column<alias_a<T>>(&T::Name) == alias_column<alias_b<T>>(&T::Name))), "
                         "where(alias_column<alias_a<T>>(&T::Id) != 2)))));");
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (SELECT Id, Name FROM t) SELECT y.Name FROM c AS x JOIN c AS y "
                                         "USING(Id, Name);")
                .code == "using namespace sqlite_orm::literals;\n"
                         "using cte_0 = decltype(1_ctealias);\n"
                         "auto rows = storage.with(cte<cte_0>().as(select(columns(&T::Id, &T::Name))), "
                         "select(alias_column<alias_b<cte_0>>(&T::Name), from<alias_a<cte_0>>(), "
                         "join<alias_b<cte_0>>(on(alias_column<alias_a<cte_0>>(&T::Id) == "
                         "alias_column<alias_b<cte_0>>(&T::Id) and alias_column<alias_a<cte_0>>(&T::Name) == "
                         "alias_column<alias_b<cte_0>>(&T::Name)))));");
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    REQUIRE(generateWithPolicy("SELECT z.Name FROM t AS x JOIN t AS z USING(Id, Name)", pol).code ==
            "constexpr orm_table_alias auto x = \"x\"_alias.for_<T>();\n"
            "constexpr orm_table_alias auto z = \"z\"_alias.for_<T>();\n"
            "auto rows = storage.select(z->*&T::Name, from<x>(), "
            "join<z>(on(x->*&T::Id == z->*&T::Id and x->*&T::Name == z->*&T::Name)));");
}

// A join of an aliased source of some other table leaves the plain source to the inferred FROM.
TEST_CASE("codegen: a plain source joined with an aliased source of another table keeps the inferred FROM") {
    REQUIRE(generate("SELECT users.name FROM users JOIN orders AS x ON x.id = users.id") ==
            "auto rows = storage.select(&Users::name, "
            "join<alias_a<Orders>>(on(alias_column<alias_a<Orders>>(&Orders::id) == &Users::id)));");
}

TEST_CASE("codegen: a self-join of an aliased and a plain source keeps the plain one C++20 style") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    auto result = generateWithPolicy("SELECT users.name FROM users AS x JOIN users ON x.id = users.id", pol);
    REQUIRE(result.code == "constexpr orm_table_alias auto x = \"x\"_alias.for_<Users>();\n"
                           "auto rows = storage.select(&Users::name, join<Users>(on(x->*&Users::id == &Users::id)));");
}

// A join that carries an ON writes its own alias out, so only the comma run ahead of it is named.
TEST_CASE("codegen: a named comma run keeps a constrained join of its own") {
    REQUIRE(generate("SELECT a.name FROM users a, users b JOIN orders c ON c.id = a.id;") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
            "from<alias_a<Users>, alias_b<Users>>(), "
            "join<alias_c<Orders>>(on(alias_column<alias_c<Orders>>(&Orders::id) == "
            "alias_column<alias_a<Users>>(&Users::id))));");
}

// `SELECT *` reads its row from the plain struct — `asterisk<T>()` names no alias — so naming the
// sources would leave the star reading a table the select no longer selects from, which SQLite
// refuses outright. The star keeps the plain leading source; the comma source after it is joined
// with its alias: beside `get_all<Users>()`, `cross_join<alias_b<Users>>()` threw `SQL logic
// error` on prepare (card 490).
TEST_CASE("codegen: a star over aliased sources is left as it was") {
    REQUIRE(generate("SELECT * FROM users u;") == "auto rows = storage.get_all<Users>();");
    REQUIRE(generate("SELECT * FROM users a, users b") ==
            "auto rows = storage.get_all<Users>(join<alias_b<Users>>(on(true)));");
}

// `get_all<T>()` writes the leading source of a bare `*` as a plain `"users"`, so a column the SQL
// qualified with that source's alias is the plain table's: `alias_column<alias_a<Users>>` named an
// `"a"` nothing declared, and `FROM "users" JOIN "posts" "b" ON "a"."id" = "b"."user_id"` threw
// `SQL logic error` on prepare (card 476). The same for every join kind, for the comma, and for a
// column the SQL left unqualified.
TEST_CASE("codegen: a star names the columns of its aliased leading source plainly") {
    REQUIRE(generate("SELECT * FROM users a JOIN posts b ON a.id = b.user_id;") ==
            "auto rows = storage.get_all<Users>(join<alias_b<Posts>>(on(c(&Users::id) == "
            "alias_column<alias_b<Posts>>(&Posts::user_id))));");
    REQUIRE(generate("SELECT * FROM users a LEFT JOIN posts b ON a.id = b.user_id WHERE a.name = 'x';") ==
            "auto rows = storage.get_all<Users>(left_join<alias_b<Posts>>(on(c(&Users::id) == "
            "alias_column<alias_b<Posts>>(&Posts::user_id))), where(c(&Users::name) == \"x\"));");
    REQUIRE(generate("SELECT * FROM users a INNER JOIN posts b ON a.id = b.user_id;") ==
            "auto rows = storage.get_all<Users>(inner_join<alias_b<Posts>>(on(c(&Users::id) == "
            "alias_column<alias_b<Posts>>(&Posts::user_id))));");
    REQUIRE(generate("SELECT * FROM users u, posts p WHERE u.id = p.user_id;") ==
            "auto rows = storage.get_all<Users>(join<alias_b<Posts>>(on(true)), where(c(&Users::id) == "
            "alias_column<alias_b<Posts>>(&Posts::user_id)));");
    REQUIRE(generate("SELECT * FROM users a ORDER BY a.name;") ==
            "auto rows = storage.get_all<Users>(order_by(&Users::name));");
    REQUIRE(generateLastOfBatch("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT); "
                                "CREATE TABLE posts (user_id INTEGER, title TEXT); "
                                "SELECT * FROM users a JOIN posts b ON id = user_id;")
                .code ==
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
            "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_b<Posts>>(&Posts::user_id), "
            "alias_column<alias_b<Posts>>(&Posts::title)), join<alias_b<Posts>>(on("
            "c(alias_column<alias_a<Users>>(&Users::id)) == alias_column<alias_b<Posts>>(&Posts::user_id))));");
}

// A self-join under two aliases: the leading one is written plainly and the other keeps its alias,
// `FROM "users" JOIN "users" "b" ON "users"."id" = "b"."id"`, which SQLite runs as written.
TEST_CASE("codegen: a star self-join names its leading source plainly") {
    REQUIRE(generate("SELECT * FROM users a JOIN users b ON a.id = b.id;") ==
            "auto rows = storage.get_all<Users>(join<alias_b<Users>>(on(c(&Users::id) == "
            "alias_column<alias_b<Users>>(&Users::id))));");
    REQUIRE(generate("SELECT * FROM users a, users b WHERE a.id = b.id;") ==
            "auto rows = storage.get_all<Users>(join<alias_b<Users>>(on(true)), where(c(&Users::id) == "
            "alias_column<alias_b<Users>>(&Users::id)));");
}

// The alias of the second source only: the leading one was plain already and stays so.
TEST_CASE("codegen: a star with an alias on its second source only") {
    REQUIRE(generate("SELECT * FROM users JOIN posts b ON users.id = b.user_id;") ==
            "auto rows = storage.get_all<Users>(join<alias_a<Posts>>(on(c(&Users::id) == "
            "alias_column<alias_a<Posts>>(&Posts::user_id))));");
}

// A column a subquery qualifies with the alias of an enclosing query's source is a correlated
// reference to that query's row, and is written the way it is there: the subquery cleared the
// aliases of the queries around it, and `a.id` came out as `&A::id`, a struct nothing declares
// (card 577). Under a bare `*` the leading source is the plain table, `&Users::id`; under a select
// list it keeps its alias, and the subquery's own aliases take the letters after it.
TEST_CASE("codegen: a subquery names a column of an enclosing query's alias through that query") {
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM posts p WHERE p.user_id = a.id);") ==
            "auto rows = storage.get_all<Users>(where(exists(select(1, from<alias_b<Posts>>(), "
            "where(alias_column<alias_b<Posts>>(&Posts::user_id) == &Users::id)))));");
    REQUIRE(generate("SELECT * FROM users a WHERE a.id IN (SELECT user_id FROM posts WHERE posts.title = a.name);") ==
            "auto rows = storage.get_all<Users>(where(in(&Users::id, select(&Posts::user_id, from<Posts>(), "
            "where(c(&Posts::title) == &Users::name)))));");
    REQUIRE(generate("SELECT a.name FROM users a WHERE EXISTS (SELECT 1 FROM posts p WHERE p.user_id = a.id);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(exists(select(1, from<alias_b<Posts>>(), where(alias_column<alias_b<Posts>>(&Posts::user_id) == "
            "alias_column<alias_a<Users>>(&Users::id))))));");
    REQUIRE(generate("SELECT a.name FROM users a WHERE EXISTS (SELECT 1 FROM users WHERE users.id = a.id + 1);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(exists(select(1, from<Users>(), where(c(&Users::id) == "
            "alias_column<alias_a<Users>>(&Users::id) + 1)))));");
    REQUIRE(generate("SELECT * FROM users a JOIN posts b ON a.id = b.user_id WHERE EXISTS (SELECT 1 FROM posts p "
                     "WHERE p.user_id = b.user_id AND p.title = a.name);") ==
            "auto rows = storage.get_all<Users>(join<alias_b<Posts>>(on(c(&Users::id) == "
            "alias_column<alias_b<Posts>>(&Posts::user_id))), where(exists(select(1, from<alias_c<Posts>>(), "
            "where(alias_column<alias_c<Posts>>(&Posts::user_id) == alias_column<alias_b<Posts>>(&Posts::user_id) "
            "and alias_column<alias_c<Posts>>(&Posts::title) == &Users::name)))));");
}

// Two levels down the qualifier is still the outermost query's, through every subquery between.
TEST_CASE("codegen: a nested subquery names a column of the outermost query's alias") {
    REQUIRE(generate("SELECT a.name FROM users a WHERE EXISTS (SELECT 1 FROM posts p WHERE EXISTS (SELECT 1 FROM "
                     "users u WHERE u.id = p.user_id AND u.id = a.id));") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(exists(select(1, from<alias_b<Posts>>(), where(exists(select(1, from<alias_c<Users>>(), "
            "where(alias_column<alias_c<Users>>(&Users::id) == alias_column<alias_b<Posts>>(&Posts::user_id) and "
            "alias_column<alias_c<Users>>(&Users::id) == alias_column<alias_a<Users>>(&Users::id)))))))));");
    REQUIRE(generate("SELECT a.name FROM users a WHERE EXISTS (SELECT 1 FROM posts WHERE EXISTS (SELECT 1 FROM "
                     "users WHERE users.id = a.id));") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(exists(select(1, from<Posts>(), where(exists(select(1, from<Users>(), where(c(&Users::id) == "
            "alias_column<alias_a<Users>>(&Users::id)))))))));");
}

// A table a subquery reads under an alias only is no name of that source: SQLite resolves
// `users.a` to the enclosing query's `users`. The subquery's alias took the qualifier, the
// condition came out as `x.a > x.a` and the subquery lost its FROM (card 612). Where the
// subquery reads the table unaliased as well, that source is the one the name qualifies.
TEST_CASE("codegen: a subquery's aliased table name qualifies the enclosing query's source") {
    REQUIRE(generate("SELECT EXISTS (SELECT a FROM users x WHERE x.a > users.a) FROM users;") ==
            "auto rows = storage.select(cast<bool>(exists(select(alias_column<alias_a<Users>>(&Users::a), "
            "from<alias_a<Users>>(), where(alias_column<alias_a<Users>>(&Users::a) > &Users::a)))), from<Users>());");
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT 1 FROM users x WHERE x.id > users.id);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(1, from<alias_a<Users>>(), "
            "where(alias_column<alias_a<Users>>(&Users::id) > &Users::id)))));");
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT 1 FROM posts WHERE EXISTS (SELECT 1 FROM users x "
                     "WHERE x.id = posts.user_id AND x.id < users.id));") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(1, from<Posts>(), "
            "where(exists(select(1, from<alias_a<Users>>(), where(alias_column<alias_a<Users>>(&Users::id) == "
            "&Posts::user_id and alias_column<alias_a<Users>>(&Users::id) < &Users::id))))))));");
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT 1 FROM users x, users WHERE x.id > users.id);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(1, from<alias_a<Users>, "
            "Users>(), where(alias_column<alias_a<Users>>(&Users::id) > &Users::id)))));");
}

// A subquery's source named like the enclosing query's alias answers for a qualified column only
// where it has that column: sqlite3 3.51.0 resolves `u.nick` under `FROM orders AS U` (or `AS u`)
// to the enclosing `users AS u`, since `orders` declares no `nick`, while `u.name` and `u.rowid`
// stay the subquery's own. The reference came out `alias_column<alias_b<Orders>>(&Orders::nick)`
// and the subquery lost its FROM (card 620).
TEST_CASE("codegen: a column a subquery's alias does not declare qualifies the enclosing alias of that name") {
    const std::string schema = "CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, nick TEXT); "
                               "CREATE TABLE orders(id INTEGER PRIMARY KEY, user_id INTEGER, title TEXT, name TEXT); "
                               "CREATE TABLE w(k TEXT PRIMARY KEY) WITHOUT ROWID;\n";
    const std::string enclosingNick =
        "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), "
        "where(exists(select(1, from<alias_b<Orders>>(), where(alias_column<alias_b<Orders>>(&Orders::title) == "
        "alias_column<alias_a<Users>>(&Users::nick))))));";
    const auto caseApart = generateLastOfBatch(
        schema + "SELECT id FROM users AS u WHERE EXISTS (SELECT 1 FROM orders AS U WHERE U.title = u.nick)");
    REQUIRE(caseApart.code == enclosingNick);
    REQUIRE(caseApart.warnings.empty());
    const auto sameSpelling = generateLastOfBatch(
        schema + "SELECT id FROM users AS u WHERE EXISTS (SELECT 1 FROM orders AS u WHERE u.title = u.nick)");
    REQUIRE(sameSpelling.code == enclosingNick);
    REQUIRE(sameSpelling.warnings.empty());
    REQUIRE(generateLastOfBatch(schema + "SELECT id FROM users AS u WHERE EXISTS (SELECT 1 FROM orders AS \"U\" "
                                         "WHERE U.name = u.name)")
                .code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), "
                         "where(exists(select(1, where(alias_column<alias_b<Orders>>(&Orders::name) == "
                         "alias_column<alias_b<Orders>>(&Orders::name))))));");
    REQUIRE(generateLastOfBatch(
                schema + "SELECT id FROM users AS u WHERE EXISTS (SELECT 1 FROM orders AS U WHERE U.id = u.rowid)")
                .code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), "
                         "where(exists(select(1, where(alias_column<alias_b<Orders>>(&Orders::id) == "
                         "alias_column<alias_b<Orders>>(&Orders::id))))));");
    // A WITHOUT ROWID table has no row id for the qualifier to reach.
    REQUIRE(generateLastOfBatch(schema +
                                "SELECT id FROM users AS u WHERE EXISTS (SELECT 1 FROM w AS U WHERE U.k = u.rowid)")
                .code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), "
                         "where(exists(select(1, from<alias_b<W>>(), where(alias_column<alias_b<W>>(&W::k) == "
                         "alias_column<alias_a<Users>>(&Users::id))))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT id FROM users AS u WHERE EXISTS (SELECT 1 FROM orders AS U WHERE "
                                         "EXISTS (SELECT 1 FROM orders AS o WHERE o.title = u.nick AND o.id = U.id))")
                .code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), "
                         "where(exists(select(1, from<alias_b<Orders>>(), where(exists(select(1, "
                         "from<alias_c<Orders>>(), where(alias_column<alias_c<Orders>>(&Orders::title) == "
                         "alias_column<alias_a<Users>>(&Users::nick) and alias_column<alias_c<Orders>>(&Orders::id) == "
                         "alias_column<alias_b<Orders>>(&Orders::id)))))))));");
}

// A CTE a subquery reads under the qualifier's name answers only for the columns it has: sqlite3
// 3.51.0 resolves `u.nick` under `FROM c AS U`, `FROM c AS u` and a CTE named `u` itself to the
// enclosing `users AS u`. The reference came out `column<cte_0>("nick")` (card 620).
TEST_CASE("codegen: a column a subquery's CTE does not declare qualifies the enclosing alias of that name") {
    const std::string schema = "CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, nick TEXT);\n";
    const std::vector<CodegenWarning> withWarning{
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string enclosingNick =
        "using namespace sqlite_orm::literals;\n"
        "using cte_0 = decltype(1_ctealias);\n"
        "constexpr auto c__z = colalias_a{};\n"
        "auto rows = storage.with(cte<cte_0>(\"z\").as(select(\"x\" >>= c__z)), "
        "select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), where(exists(select(1, "
        "from<cte_0>(), where(column<cte_0>(c__z) == alias_column<alias_a<Users>>(&Users::nick)))))));";
    const auto caseApart = generateLastOfBatch(schema + "WITH c(z) AS (SELECT 'x') SELECT id FROM users AS u WHERE "
                                                        "EXISTS (SELECT 1 FROM c AS U WHERE U.z = u.nick)");
    REQUIRE(caseApart.code == enclosingNick);
    REQUIRE(caseApart.warnings == withWarning);
    const auto sameSpelling = generateLastOfBatch(schema + "WITH c(z) AS (SELECT 'x') SELECT id FROM users AS u "
                                                           "WHERE EXISTS (SELECT 1 FROM c AS u WHERE u.z = u.nick)");
    REQUIRE(sameSpelling.code == enclosingNick);
    REQUIRE(sameSpelling.warnings == withWarning);
    const auto namedByAs = generateLastOfBatch(schema + "WITH c AS (SELECT 'x' AS z) SELECT id FROM users AS u "
                                                        "WHERE EXISTS (SELECT 1 FROM c AS U WHERE U.z = u.nick)");
    REQUIRE(namedByAs.code == enclosingNick);
    REQUIRE(namedByAs.warnings == withWarning);
    const auto cteNamedAlike = generateLastOfBatch(schema + "WITH u(z) AS (SELECT 'x') SELECT id FROM users AS u "
                                                            "WHERE EXISTS (SELECT 1 FROM u WHERE u.z = u.nick)");
    REQUIRE(cteNamedAlike.code ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto u__z = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"z\").as(select(\"x\" >>= u__z)), "
            "select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), where(exists(select(1, "
            "from<cte_0>(), where(column<cte_0>(u__z) == alias_column<alias_a<Users>>(&Users::nick)))))));");
    REQUIRE(cteNamedAlike.warnings == withWarning);
}

// A CTE written as `SELECT *` carries the columns of the tables its star reads: sqlite3 3.51.0
// resolves `u.nick` under `FROM c AS U` over `c AS (SELECT * FROM orders)` to the enclosing `users
// AS u`, since `orders` declares no `nick`, as it does a bare `nick` under `FROM c`. The reference
// came out `column<cte_0>(&Orders::nick)` and the subquery lost its FROM (card 632).
TEST_CASE("codegen: a column a subquery's star CTE does not carry qualifies the enclosing alias of that name") {
    const std::string schema = "CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, nick TEXT); "
                               "CREATE TABLE orders(id INTEGER PRIMARY KEY, user_id INTEGER, title TEXT, name TEXT);\n";
    const std::vector<CodegenWarning> withWarning{
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string enclosingNick =
        "using namespace sqlite_orm::literals;\n"
        "using cte_0 = decltype(1_ctealias);\n"
        "auto rows = storage.with(cte<cte_0>().as(select(asterisk<Orders>())), "
        "select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), where(exists(select(1, "
        "from<cte_0>(), where(column<cte_0>(&Orders::title) == alias_column<alias_a<Users>>(&Users::nick)))))));";
    const auto caseApart = generateLastOfBatch(schema + "WITH c AS (SELECT * FROM orders) SELECT id FROM users AS u "
                                                        "WHERE EXISTS (SELECT 1 FROM c AS U WHERE U.title = u.nick)");
    REQUIRE(caseApart.code == enclosingNick);
    REQUIRE(caseApart.warnings == withWarning);
    const auto sameSpelling =
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM orders) SELECT id FROM users AS "
                                     "u WHERE EXISTS (SELECT 1 FROM c AS u WHERE u.title = u.nick)");
    REQUIRE(sameSpelling.code == enclosingNick);
    REQUIRE(sameSpelling.warnings == withWarning);
    const auto qualifiedStar = generateLastOfBatch(schema + "WITH c AS (SELECT orders.* FROM orders) SELECT id FROM "
                                                            "users AS u WHERE EXISTS (SELECT 1 FROM c AS U WHERE "
                                                            "U.title = u.nick)");
    REQUIRE(qualifiedStar.code == enclosingNick);
    REQUIRE(qualifiedStar.warnings == withWarning);
    const auto unqualified = generateLastOfBatch(schema + "WITH c AS (SELECT * FROM orders) SELECT id FROM users AS u "
                                                          "WHERE EXISTS (SELECT 1 FROM c WHERE title = nick)");
    REQUIRE(unqualified.code == enclosingNick);
    REQUIRE(unqualified.warnings == withWarning);
}

// SQLite reads a name of the row id qualified by two sources of the FROM from each of them that
// has a row id: sqlite3 3.51.0 refuses `u.rowid` over `FROM users AS u, orders AS U` as ambiguous
// and takes it as `users`'s where the other source is a WITHOUT ROWID table or a view (card 620).
TEST_CASE("codegen: a row id qualified by two sources of the FROM is ambiguous where both have one") {
    const std::string schema = "CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, nick TEXT); "
                               "CREATE TABLE orders(id INTEGER PRIMARY KEY, user_id INTEGER, title TEXT, name TEXT); "
                               "CREATE TABLE w(k TEXT PRIMARY KEY) WITHOUT ROWID; "
                               "CREATE VIEW v AS SELECT id AS a FROM users;\n";
    const auto ambiguous = generateLastOfBatch(schema + "SELECT u.rowid FROM users AS u, orders AS U");
    REQUIRE(ambiguous.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), "
                              "from<alias_a<Users>, alias_b<Orders>>());");
    REQUIRE(ambiguous.warnings == std::vector<CodegenWarning>{CodegenWarning{
                                      "SQLite reports ambiguous column name: u.rowid — more than one source of the "
                                      "FROM is named u",
                                      SourceLocation{2, 8},
                                      7}});
    const auto withoutRowid = generateLastOfBatch(schema + "SELECT u.rowid FROM w AS u, users AS U");
    REQUIRE(withoutRowid.code == "auto rows = storage.select(alias_column<alias_b<Users>>(&Users::id), "
                                 "from<alias_a<W>, alias_b<Users>>());");
    REQUIRE(withoutRowid.warnings.empty());
    const auto view = generateLastOfBatch(schema + "SELECT u.rowid FROM users AS u, v AS U");
    REQUIRE(view.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), "
                         "from<alias_a<Users>, alias_b<V>>());");
    REQUIRE(view.warnings.empty());
}

// Under a bare `*` the aliased leading source would be the plain `"users"`, and a subquery reading
// `users` unaliased names its own row by that name: the generated `a.id` was the subquery's `id`,
// and SQLite's is the outer row's, so only a warning was left (card 630). The form of the star is
// settled before a single subquery is generated: one reading the alias past a FROM of its own that
// reads the table plain — unaliased, leading a bare `*`, NATURAL joined — at any depth and in any
// clause keeps the alias, `asterisk<alias_a<T>>()`, the one form that takes one.
TEST_CASE("codegen: a star keeps its leading alias a subquery reads past the plain table") {
    const auto result =
        generateFull("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users WHERE users.id = a.id + 1);");
    REQUIRE(result.code ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), where(exists(select(1, "
            "from<Users>(), where(c(&Users::id) == alias_column<alias_a<Users>>(&Users::id) + 1)))));");
    REQUIRE(result.warnings.empty());
    REQUIRE(std::none_of(result.decisionPoints.begin(), result.decisionPoints.end(), [](const DecisionPoint& point) {
        return point.category == "api_level";
    }));
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users WHERE users.id = A.id + 1);") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), where(exists(select(1, "
            "from<Users>(), where(c(&Users::id) == alias_column<alias_a<Users>>(&Users::id) + 1)))));");
    REQUIRE(generate("SELECT * FROM users a WHERE a.id IN (SELECT users.id FROM users WHERE users.id > a.id);") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), "
            "where(in(alias_column<alias_a<Users>>(&Users::id), select(&Users::id, from<Users>(), "
            "where(c(&Users::id) > alias_column<alias_a<Users>>(&Users::id))))));");
    REQUIRE(generate("SELECT * FROM users a WHERE (SELECT max(users.id) FROM users WHERE users.name = a.name) > 0;") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), "
            "where(c(select(max(&Users::id), from<Users>(), where(c(&Users::name) == "
            "alias_column<alias_a<Users>>(&Users::name)))) > 0));");
    REQUIRE(generate("SELECT * FROM users a ORDER BY (SELECT count(*) FROM users WHERE users.id < a.id) LIMIT 2;") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), "
            "order_by(select(count<Users>(), from<Users>(), where(c(&Users::id) < "
            "alias_column<alias_a<Users>>(&Users::id)))), limit(2));");
}

// The plain table may be read further down, by a FROM that leads a bare `*` or joins it NATURAL,
// and the star may be a subquery's; a nearer FROM naming a source `a` itself hides the outer alias.
TEST_CASE("codegen: a star keeps its leading alias a nested subquery reads past the plain table") {
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM posts WHERE EXISTS (SELECT 1 FROM users "
                     "WHERE users.id = a.id));") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), where(exists(select(1, "
            "from<Posts>(), where(exists(select(1, from<Users>(), where(c(&Users::id) == "
            "alias_column<alias_a<Users>>(&Users::id)))))))));");
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT * FROM users b WHERE b.id = a.id + 1);") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), "
            "where(exists(select(asterisk<Users>(), from<Users>(), where(c(&Users::id) == "
            "alias_column<alias_a<Users>>(&Users::id) + 1)))));");
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM posts NATURAL JOIN users b WHERE "
                     "posts.user_id = a.id);") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), where(exists(select(1, "
            "from<Posts>(), natural_join<alias_b<Users>>(), where(c(&Posts::user_id) == "
            "alias_column<alias_a<Users>>(&Users::id))))));");
    REQUIRE(generate("SELECT title FROM posts WHERE EXISTS (SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users "
                     "WHERE users.id = a.id + 1));") ==
            "auto rows = storage.select(&Posts::title, from<Posts>(), where(exists(select(asterisk<alias_a<Users>>(), "
            "from<alias_a<Users>>(), where(exists(select(1, from<Users>(), where(c(&Users::id) == "
            "alias_column<alias_a<Users>>(&Users::id) + 1))))))));");
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users a "
                     "WHERE a.id = users.id));") ==
            "auto rows = storage.get_all<Users>(where(exists(select(1, from<Users>(), where(exists(select(1, "
            "from<alias_b<Users>>(), where(alias_column<alias_b<Users>>(&Users::id) == &Users::id))))))));");
}

// The alias a star reads is held while its subqueries are generated, and those swap the alias
// maps of the context: a pointer into them was left dangling, and the statement ended in bad_alloc.
// The FROM is written out: the plain `&Users::id` of the join was weighed as a column of the
// aliased `a` written plainly, the FROM was left to sqlite_orm, and it collected the subquery's
// `posts` into it — `FROM "posts", "users" "a" JOIN "users"`, three times the rows SQLite answers.
TEST_CASE("codegen: a star reading its leading alias survives a subquery") {
    REQUIRE(generate("SELECT * FROM users a JOIN users ON a.id = users.id WHERE EXISTS (SELECT 1 FROM posts WHERE "
                     "posts.user_id = a.id);") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>>(), "
            "join<Users>(on(alias_column<alias_a<Users>>(&Users::id) == &Users::id)), where(exists(select(1, "
            "from<Posts>(), where(c(&Posts::user_id) == alias_column<alias_a<Users>>(&Users::id))))));");
    REQUIRE(generate("SELECT a.id FROM users a JOIN users ON a.id = users.id WHERE EXISTS (SELECT 1 FROM posts WHERE "
                     "posts.user_id = a.id);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::id), from<alias_a<Users>>(), "
            "join<Users>(on(alias_column<alias_a<Users>>(&Users::id) == &Users::id)), where(exists(select(1, "
            "from<Posts>(), where(c(&Posts::user_id) == alias_column<alias_a<Users>>(&Users::id))))));");
}

// An enclosing source NATURAL joined under an alias is still written as the plain `"users"`, and
// a subquery reading `users` unaliased names its own row by that name: warned of, anchored on the
// reference.
TEST_CASE("codegen: an enclosing NATURAL joined alias a subquery reads plainly as well is warned of") {
    const auto result = generateFull(
        "SELECT * FROM posts NATURAL JOIN users a WHERE EXISTS (SELECT 1 FROM users WHERE users.id = a.id);");
    REQUIRE(result.code == "auto rows = storage.get_all<Posts>(natural_join<alias_a<Users>>(), "
                           "where(exists(select(1, where(c(&Users::id) == &Users::id)))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                joinStarWarning(SourceLocation{1, 1}, 97),
                CodegenWarning{"a.id is a column of an enclosing query's source that sqlite_orm writes as plain table "
                               "users, and a nearer FROM reads that table with no alias as well; SQLite resolves the "
                               "generated column to the nearer row",
                               SourceLocation{1, 93},
                               4}});
}

// The same table aliased in the subquery is no shadowing, but the outer `a.id` still comes out as
// the plain `&Users::id`, and it was weighed as the subquery's own mention of `Users`: an aliased
// source of that struct then dropped `from<alias_b<Users>>()`, and sqlite_orm, inferring `FROM
// "users", "users" "b"`, read the inner `"users"` row for the outer one — every user where SQLite
// answers those with a successor. A correlated mention widens the inferred FROM and no more.
TEST_CASE("codegen: a subquery aliasing the table a star reads keeps its FROM") {
    const auto result =
        generateFull("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users u WHERE u.id = a.id + 1);");
    REQUIRE(result.code == "auto rows = storage.get_all<Users>(where(exists(select(1, from<alias_b<Users>>(), "
                           "where(alias_column<alias_b<Users>>(&Users::id) == c(&Users::id) + 1)))));");
    REQUIRE(result.warnings.empty());
    REQUIRE(generate("SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users u WHERE u.name = a.name);") ==
            "auto rows = storage.get_all<Users>(where(exists(select(1, from<alias_b<Users>>(), "
            "where(alias_column<alias_b<Users>>(&Users::name) == &Users::name)))));");
}

// Where the FROM reads the table of the aliased leading source unaliased too, the plain name is
// taken — `FROM "users" JOIN "users"` is ambiguous to SQLite — so the star reads the alias, and
// `asterisk<alias_a<T>>()` is the one form that takes one: neither `get_all<T>()` nor `object<T>()`
// does, so there is no api_level to choose.
TEST_CASE("codegen: a star reads its leading alias where the table is also read unaliased") {
    const auto result = generateFull("SELECT * FROM users a JOIN users ON a.id = users.id;");
    REQUIRE(result.code == "auto rows = storage.select(asterisk<alias_a<Users>>(), join<Users>(on("
                           "alias_column<alias_a<Users>>(&Users::id) == &Users::id)));");
    REQUIRE(std::none_of(result.decisionPoints.begin(), result.decisionPoints.end(), [](const DecisionPoint& point) {
        return point.category == "api_level";
    }));
    // The batch declares no `users`, so the star is not spelled out by column (card 658).
    REQUIRE(result.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 1}, 51)});
    REQUIRE(generate("SELECT * FROM users a, users WHERE a.id = users.id;") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), from<alias_a<Users>, Users>(), "
            "where(alias_column<alias_a<Users>>(&Users::id) == &Users::id));");
    REQUIRE(generate("SELECT title FROM posts WHERE EXISTS (SELECT * FROM users a JOIN users ON a.id = users.id);") ==
            "auto rows = storage.select(&Posts::title, from<Posts>(), where(exists(select(asterisk<alias_a<Users>>(), "
            "join<Users>(on(alias_column<alias_a<Users>>(&Users::id) == &Users::id))))));");
}

TEST_CASE("codegen: a star subquery names the columns of its aliased leading source plainly") {
    REQUIRE(
        generate("SELECT title FROM posts WHERE EXISTS (SELECT * FROM users a JOIN posts b ON a.id = b.user_id);") ==
        "auto rows = storage.select(&Posts::title, from<Posts>(), where(exists(select(asterisk<Users>(), "
        "join<alias_b<Posts>>(on(c(&Users::id) == alias_column<alias_b<Posts>>(&Posts::user_id)))))));");
}

// A subquery answers for its own sources, and the enclosing select answers for the widening its
// mention of them would cause.
TEST_CASE("codegen: a subquery over aliased sources names its own sources") {
    REQUIRE(generate("SELECT name FROM users WHERE id IN (SELECT COUNT(*) FROM orders o);") ==
            "auto rows = storage.select(&Users::name, from<Users>(), where(in(&Users::id, "
            "select(count<alias_a<Orders>>(), from<alias_a<Orders>>()))));");
}

// The named FROM is a form the SQL did not write, so the generated code explains itself.
TEST_CASE("codegen: naming the sources of an aliased select carries its comment") {
    REQUIRE(generateFull("SELECT COUNT(*) FROM users u;").comments ==
            std::vector<CodegenComment>{CodegenComment{kAliasedFromSourcesComment, SourceLocation{1, 1}, 28}});
    REQUIRE(generateFull("SELECT a.name FROM users a, users b").comments ==
            std::vector<CodegenComment>{CodegenComment{kAliasedFromSourcesComment, SourceLocation{1, 1}, 35}});
    REQUIRE(generateFull("SELECT u.name FROM users u").comments.empty());
}

// Whether the sources have to be named is only settled once every clause is generated: a
// `count(*)` standing in a HAVING or an ORDER BY names the aliased source just as one among the
// result columns does, and `count<alias_a<T>>()` carries no table into an inferred FROM. Deciding
// before the tail clauses left such a select with no FROM at all — `SELECT 1 GROUP BY 1 HAVING
// COUNT(*) > 1` — so the clause is written at one point, after them.
TEST_CASE("codegen: COUNT(*) in HAVING over an aliased source names the source") {
    REQUIRE(generate("SELECT 1 FROM users u GROUP BY 1 HAVING COUNT(*) > 1;") ==
            "auto rows = storage.select(1, from<alias_a<Users>>(), group_by(1).having(count<alias_a<Users>>() > 1));");
}

TEST_CASE("codegen: COUNT(*) in ORDER BY over an aliased source names the source") {
    REQUIRE(generate("SELECT name FROM users u GROUP BY name ORDER BY COUNT(*) DESC;") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "group_by(alias_column<alias_a<Users>>(&Users::name)), order_by(count<alias_a<Users>>()).desc());");
}

// The named FROM stands ahead of the clauses that follow it, whichever of them the `count(*)` was
// generated into.
TEST_CASE("codegen: a FROM named for a HAVING stands before the clauses that follow") {
    REQUIRE(generate("SELECT 1 FROM users u GROUP BY 1 HAVING COUNT(*) > 1 LIMIT 1;") ==
            "auto rows = storage.select(1, from<alias_a<Users>>(), group_by(1).having(count<alias_a<Users>>() > 1), "
            "limit(1));");
}

// A subquery in the HAVING answers for its own sources, and the outer select still answers for
// its own: left unnamed, the outer FROM took in the source of the subquery and gave two sources
// the one alias `"a"`, which SQLite refuses. The subquery's alias takes the letter after the
// outer one's.
TEST_CASE("codegen: a subquery in HAVING leaves the outer FROM named") {
    REQUIRE(generate("SELECT uid FROM orders o GROUP BY uid HAVING COUNT(*) > "
                     "(SELECT COUNT(*) FROM users u WHERE u.id > 2);") ==
            "auto rows = storage.select(alias_column<alias_a<Orders>>(&Orders::uid), from<alias_a<Orders>>(), "
            "group_by(alias_column<alias_a<Orders>>(&Orders::uid)).having(count<alias_a<Orders>>() > "
            "select(count<alias_b<Users>>(), from<alias_b<Users>>(), "
            "where(alias_column<alias_b<Users>>(&Users::id) > 2))));");
}

// A join carrying an ON writes its own alias out, so only the source the `count(*)` stands for is
// named — and the join keeps its place after it.
TEST_CASE("codegen: COUNT(*) over an aliased source next to a constrained join") {
    REQUIRE(generate("SELECT COUNT(*) FROM users u JOIN orders o ON u.id = o.uid;") ==
            "auto rows = storage.select(count<alias_a<Users>>(), from<alias_a<Users>>(), "
            "join<alias_b<Orders>>(on(alias_column<alias_a<Users>>(&Users::id) == "
            "alias_column<alias_b<Orders>>(&Orders::uid))));");
}

TEST_CASE("codegen: naming the sources for a COUNT(*) in HAVING carries its comment") {
    REQUIRE(generateFull("SELECT 1 FROM users u GROUP BY 1 HAVING COUNT(*) > 1;").comments ==
            std::vector<CodegenComment>{CodegenComment{kAliasedFromSourcesComment, SourceLocation{1, 1}, 52}});
}

// A bare `*` reads its row from the plain struct — `get_all<T>()` and `asterisk<T>()` name no
// alias — so no reference of such a select may name one either: `ORDER BY "a"."id"` over
// `FROM "users"` is an alias SQLite never sees declared, and in the `asterisk` alternative the
// alias arrives as a second, unaliased source and the select answers the product of the two.
// Every reference of a select has to name the recordset its row is read from.
TEST_CASE("codegen: a star over an aliased source keeps the plain column form") {
    REQUIRE(generate("SELECT * FROM users u WHERE id > 1;") ==
            "auto rows = storage.get_all<Users>(where(c(&Users::id) > 1));");
    REQUIRE(generate("SELECT * FROM users AS u WHERE id > 1;") ==
            "auto rows = storage.get_all<Users>(where(c(&Users::id) > 1));");
    REQUIRE(generate("SELECT * FROM users u ORDER BY id;") ==
            "auto rows = storage.get_all<Users>(order_by(&Users::id));");
    REQUIRE(generate("SELECT * FROM users u GROUP BY uid;") ==
            "auto rows = storage.get_all<Users>(group_by(&Users::uid));");
}

// The alternative the decision point offers is generated code of its own, and the playground and
// Studio hand it to their users: it reads the same plain struct the `get_all` form does.
TEST_CASE("codegen: the asterisk alternative of an aliased star keeps the plain column form") {
    auto result = generateFull("SELECT * FROM users u WHERE id > 1;");
    REQUIRE(result.decisionPoints.at(0).options.at(1).code ==
            "auto rows = storage.select(object<Users>(), where(c(&Users::id) > 1));");
    REQUIRE(result.decisionPoints.at(0).options.at(2).code ==
            "auto rows = storage.select(asterisk<Users>(), where(c(&Users::id) > 1));");
}

// A `*` the SQL qualified with the alias does read the alias — `asterisk<alias_a<T>>()` names it —
// so there the unqualified column of the same select is the alias's own, and the two agree again.
TEST_CASE("codegen: a qualified star over an aliased source keeps the alias column form") {
    REQUIRE(generate("SELECT u.* FROM users u ORDER BY id;") ==
            "auto rows = storage.select(asterisk<alias_a<Users>>(), "
            "order_by(alias_column<alias_a<Users>>(&Users::id)));");
}

// Once the columns of an aliased source name the alias, the base struct is no longer a recordset
// the clauses of that select leave unnamed — but a subquery over the same table still names it
// plainly, and that mention was reaching the invariant the pinned FROM rests on and vetoing it.
// The FROM then stayed implicit, sqlite_orm collected both mentions into it, and
// `SELECT name FROM users u WHERE id IN (SELECT id FROM users WHERE id > 1)` came back with nine
// rows where SQLite answers two (card 1868205961584313865). Only the mentions a select makes
// itself are asked about now: a subquery answers for its own FROM, which the outer one does not
// reach. Rows checked against sqlite3 3.51 in `codegen_tests_runtime_values.cpp`.
TEST_CASE("codegen: a subquery over the same table as an aliased source pins the outer FROM down") {
    REQUIRE(generate("SELECT name FROM users u WHERE id IN (SELECT id FROM users WHERE id > 1);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(in(alias_column<alias_a<Users>>(&Users::id), select(&Users::id, where(c(&Users::id) > 1)))));");
    REQUIRE(generate("SELECT name FROM users u WHERE id > (SELECT MIN(id) FROM users);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(c(alias_column<alias_a<Users>>(&Users::id)) > select(min(&Users::id))));");
    REQUIRE(generate("SELECT name, (SELECT COUNT(*) FROM users) FROM users u;") ==
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::name), "
            "select(count<Users>())), from<alias_a<Users>>());");
    REQUIRE(generate("SELECT name FROM users u ORDER BY (SELECT COUNT(*) FROM users), name;") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "multi_order_by(order_by(select(count<Users>())), "
            "order_by(alias_column<alias_a<Users>>(&Users::name))));");
}

// The same with a join beside it: the FROM still names only the source sqlite_orm has to infer,
// the joined one arriving through its own clause.
TEST_CASE("codegen: a subquery over the same table names only the inferred aliased source") {
    REQUIRE(generate("SELECT u.name FROM users u JOIN orders o ON u.id = o.uid "
                     "WHERE id IN (SELECT id FROM users);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "join<alias_b<Orders>>(on(alias_column<alias_a<Users>>(&Users::id) == "
            "alias_column<alias_b<Orders>>(&Orders::uid))), "
            "where(in(alias_column<alias_a<Users>>(&Users::id), select(&Users::id))));");
}

// The subquery decides for itself, and its own code names the table it reads, so it is left with
// the FROM sqlite_orm infers for it. The outer FROM does not reach that level either way.
TEST_CASE("codegen: a subquery over the same table keeps its own FROM implicit") {
    REQUIRE(generate("SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM users WHERE users.id > 2);") ==
            "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
            "where(exists(select(1, where(c(&Users::id) > 2)))));");
}

// A statement that names no recordset at all leaves sqlite_orm nothing to build a FROM out of, and
// the table is dropped rather than widened: `SELECT row_number() OVER () FROM users` ran as
// `SELECT ROW_NUMBER() OVER ()` and answered with one row where SQLite answers with one per row of
// the table — code that compiles, runs and is silently wrong (card 1868386485619656482). Naming the
// sources is what brings the table back. Row counts checked against sqlite3 3.51 in
// `codegen_tests_runtime_values.cpp`.
TEST_CASE("codegen: a select naming no recordset carries its FROM") {
    REQUIRE(generate("SELECT row_number() OVER () FROM users;") ==
            "auto rows = storage.select(row_number().over(), from<Users>());");
    REQUIRE(generate("SELECT 1 FROM users;") == "auto rows = storage.select(1, from<Users>());");
    REQUIRE(generate("SELECT random() FROM users;") ==
            "auto rows = storage.select(sqlite_orm::random(), from<Users>());");
}

// The FROM still names only the sources sqlite_orm has to infer: a joined table arrives through its
// own clause, and an aliased source is named by the alias the clauses of the select use.
TEST_CASE("codegen: a select naming no recordset carries the sources it infers") {
    REQUIRE(generate("SELECT 1 FROM users, orders;") ==
            "auto rows = storage.select(1, from<Users>(), cross_join<Orders>());");
    REQUIRE(generate("SELECT 1 FROM users JOIN orders ON 1;") ==
            "auto rows = storage.select(1, from<Users>(), join<Orders>(on(1)));");
    REQUIRE(generate("SELECT 1 FROM users u;") == "auto rows = storage.select(1, from<alias_a<Users>>());");
    REQUIRE(generate("SELECT 1 FROM users LIMIT 2;") == "auto rows = storage.select(1, from<Users>(), limit(2));");
}

// A select with no FROM of its own has no source to name, and a select whose code does name one is
// left as it was: the form only changes where the FROM would otherwise be lost.
TEST_CASE("codegen: a select with nothing to name keeps its FROM implicit") {
    REQUIRE(generate("SELECT 1;") == "auto rows = storage.select(1);");
    REQUIRE(generate("SELECT COUNT(*) FROM users;") == "auto rows = storage.select(count<Users>());");
    REQUIRE(generate("SELECT 1 FROM users WHERE id > 0;") ==
            "auto rows = storage.select(1, where(c(&Users::id) > 0));");
}

// Every level decides for itself, so a subquery that names nothing gets its own FROM the same way —
// the `EXISTS` below answered the same for every row on master because its `SELECT 1 FROM orders`
// went out with no table at all.
TEST_CASE("codegen: a subquery naming no recordset carries its own FROM") {
    REQUIRE(generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM orders);") ==
            "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Orders>()))));");
    REQUIRE(generate("SELECT (SELECT 1 FROM orders) FROM users;") ==
            "auto rows = storage.select(as_optional(select(1, from<Orders>())), from<Users>());");
    REQUIRE(generate("SELECT 1 FROM users UNION SELECT 2 FROM orders;") ==
            "auto rows = storage.select(union_(select(1, from<Users>()), select(2, from<Orders>())));");
    REQUIRE(generate("INSERT INTO orders SELECT 1 FROM users;") ==
            "storage.insert(into<Orders>(), select(1, from<Users>()));");
}

// A mention sqlite_orm cannot see is no FROM to infer from either. `match_t` holds the field it
// compares, but `ast_iterator<match_t<Field, X>>` walks `node.argument` and nothing else, so a
// table named inside a MATCH reaches the inferred FROM through nothing: `SELECT iif(a MATCH 'x',
// 1, 2) FROM users` ran as `SELECT IIF("users"."a" MATCH 'x', 1, 2)` — no FROM at all — and threw
// `SQL logic error` (card 1868412795247134567). The mention is the select's own all the same, so
// the FROM written out for it names what every other clause of that select names: the alias where
// the source carries one, and the source of that level alone where a subquery holds the MATCH.
// Row counts checked against sqlite3 3.51 in `codegen_tests_runtime_values.cpp`.
TEST_CASE("codegen: a table named only inside a MATCH carries its FROM") {
    REQUIRE(generate("SELECT iif(a MATCH 'x', 1, 2) FROM users;") ==
            "auto rows = storage.select(iif(match(&Users::a, \"x\"), 1, 2), from<Users>());");
    REQUIRE(generate("SELECT CAST((a MATCH 'x') AS INTEGER) FROM users;") ==
            "auto rows = storage.select(as_optional(cast<int64_t>(match(&Users::a, \"x\"))), from<Users>());");
    REQUIRE(generate("SELECT 1 FROM users WHERE a MATCH 'x';") ==
            "auto rows = storage.select(1, from<Users>(), where(match(&Users::a, \"x\")));");
    REQUIRE(generate("SELECT iif(u.a MATCH 'x', 1, 2) FROM users u;") ==
            "auto rows = storage.select(iif(match(alias_column<alias_a<Users>>(&Users::a), \"x\"), 1, 2), "
            "from<alias_a<Users>>());");
    REQUIRE(generate("SELECT id FROM users WHERE EXISTS (SELECT iif(uid MATCH 'x', 1, 2) FROM orders);") ==
            "auto rows = storage.select(&Users::id, from<Users>(), where(exists(select(iif(match(&Orders::uid, "
            "\"x\"), 1, 2), from<Orders>()))));");
}

// Anything beside the MATCH that names the table is a mention sqlite_orm does see, and the FROM it
// infers from that one is the FROM the SQL asked for: the form changes only where the MATCH holds
// the only mention there is.
TEST_CASE("codegen: a MATCH beside a mention sqlite_orm sees keeps its FROM implicit") {
    REQUIRE(generate("SELECT (a MATCH 'x') AND id = 1 FROM users;") ==
            "auto rows = storage.select(as_optional(match(&Users::a, \"x\") and c(&Users::id) == 1));");
    REQUIRE(generate("SELECT id FROM users WHERE a MATCH 'x';") ==
            "auto rows = storage.select(&Users::id, where(match(&Users::a, \"x\")));");
}

// The seam between the two mentions neither half of the criterion can be inferred from. A table
// named under a MATCH is this select's own and yet invisible to sqlite_orm; one named by a subquery
// is visible and yet not this select's own. Put both in one select and asking a single set gets it
// wrong whichever set that is: weigh the losing half by every own mention and the MATCH covers it,
// weigh it by every visible mention and the subquery does, and either way the select goes out with
// no table at all. Both fixes were in the tree before such a shape was, which is how the second of
// them silently undid the first. The last statement is the companion that holds either way — the
// subquery names a table of its own, so the widening half carries the FROM without this seam.
// Row counts checked against sqlite3 3.51 in `codegen_tests_runtime_values.cpp`.
TEST_CASE("codegen: a table named under a MATCH and by a subquery alone carries its FROM") {
    REQUIRE(generate("SELECT 1 FROM users WHERE a MATCH 'x' AND EXISTS (SELECT 1 FROM users);") ==
            "auto rows = storage.select(1, from<Users>(), where(match(&Users::a, \"x\") and "
            "exists(select(1, from<Users>()))));");
    REQUIRE(generate("SELECT 1 FROM users WHERE a MATCH 'x' AND (SELECT 1 FROM users LIMIT 1);") ==
            "auto rows = storage.select(1, from<Users>(), where(c(match(&Users::a, \"x\")) and "
            "select(1, from<Users>(), limit(1))));");
    REQUIRE(generate("SELECT iif(a MATCH 'x', 1, 2) FROM users WHERE EXISTS (SELECT 1 FROM users);") ==
            "auto rows = storage.select(iif(match(&Users::a, \"x\"), 1, 2), from<Users>(), "
            "where(exists(select(1, from<Users>()))));");
    REQUIRE(generate("SELECT 1 FROM users WHERE a MATCH 'x' AND EXISTS (SELECT 1 FROM orders);") ==
            "auto rows = storage.select(1, from<Users>(), where(match(&Users::a, \"x\") and "
            "exists(select(1, from<Orders>()))));");
}

// A subquery naming a table the outer FROM already covers used to cancel the criterion out: the
// mention it leaves behind is one that FROM stands for, so nothing looked wider, and the set of
// mentions was not empty either, so nothing looked lost — and the outer select went out with no
// table at all, answering one row where SQLite answers one per row of the table (card
// 1868936178586092581). What a subquery names is not a FROM this level can infer from: only the
// mentions a select makes itself are. Row counts checked against sqlite3 3.51 in
// `codegen_tests_runtime_values.cpp`.
TEST_CASE("codegen: a select whose subquery names its own table carries its FROM") {
    REQUIRE(generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users);") ==
            "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Users>()))));");
    REQUIRE(generate("SELECT (SELECT 1 FROM users LIMIT 1) FROM users;") ==
            "auto rows = storage.select(as_optional(select(1, from<Users>(), limit(1))), from<Users>());");
    REQUIRE(generate("SELECT 1 FROM users WHERE (SELECT 1 FROM users LIMIT 1);") ==
            "auto rows = storage.select(1, from<Users>(), where(select(1, from<Users>(), limit(1))));");
    REQUIRE(generate("SELECT 1 FROM users ORDER BY (SELECT 1 FROM users LIMIT 1);") ==
            "auto rows = storage.select(1, from<Users>(), order_by(select(1, from<Users>(), limit(1))));");
    REQUIRE(generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users) LIMIT 2;") ==
            "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Users>()))), limit(2));");
    REQUIRE(generate("SELECT 1 FROM orders WHERE EXISTS (SELECT 1 FROM orders);") ==
            "auto rows = storage.select(1, from<Orders>(), where(exists(select(1, from<Orders>()))));");
    REQUIRE(generate("SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM users);") ==
            "auto rows = storage.select(1, from<alias_a<Users>>(), where(exists(select(1, from<Users>()))));");
}

// The mentions of the subquery still answer for the width of this FROM, so the sources it names
// are the ones sqlite_orm has to infer and no more: a joined table arrives through its own clause,
// and every level of a nest gets the FROM its own code leaves it without.
TEST_CASE("codegen: a select whose subquery names its own table names the sources it infers") {
    REQUIRE(generate("SELECT 1 FROM users, orders WHERE EXISTS (SELECT 1 FROM users);") ==
            "auto rows = storage.select(1, from<Users>(), cross_join<Orders>(), "
            "where(exists(select(1, from<Users>()))));");
    REQUIRE(generate("SELECT 1 FROM users JOIN orders ON 1 WHERE EXISTS (SELECT 1 FROM orders);") ==
            "auto rows = storage.select(1, from<Users>(), join<Orders>(on(1)), "
            "where(exists(select(1, from<Orders>()))));");
    REQUIRE(generate("SELECT 1 FROM users GROUP BY 1 HAVING EXISTS (SELECT 1 FROM users);") ==
            "auto rows = storage.select(1, from<Users>(), group_by(1).having(exists(select(1, from<Users>()))));");
    REQUIRE(generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users));") ==
            "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Users>(), "
            "where(exists(select(1, from<Users>())))))));");
    REQUIRE(generate("INSERT INTO orders SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users);") ==
            "storage.insert(into<Orders>(), select(1, from<Users>(), where(exists(select(1, from<Users>())))));");
}

// A mention a subquery makes with a column of its own is one this FROM covers, and the statement
// used to lean on it: sqlite_orm collected it into the outer FROM and the rows came out right by
// accident. The FROM is written out all the same — what the subquery names answers for its own
// level.
TEST_CASE("codegen: a select leaning on a mention its subquery made carries its FROM") {
    REQUIRE(generate("SELECT 1 FROM users WHERE EXISTS (SELECT a FROM users);") ==
            "auto rows = storage.select(1, from<Users>(), where(exists(select(&Users::a))));");
    REQUIRE(generate("SELECT 1 FROM users ORDER BY (SELECT a FROM users LIMIT 1);") ==
            "auto rows = storage.select(1, from<Users>(), order_by(select(&Users::a, limit(1))));");
}

// The same for a select over a CTE that names no recordset of its own: with nothing for sqlite_orm
// to infer a FROM from it came out with none at all and answered one row where SQLite answers three.
TEST_CASE("codegen: a select over a CTE naming no recordset carries its FROM") {
    REQUIRE(generate("WITH recent AS (SELECT id FROM users) SELECT 1 FROM recent;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), select(1, from<cte_0>()));");
}

// An IS is never NULL, but it is a `bool` like the comparison beside it, and the arms of a compound
// are read back through one type: the `=` arm is widened, so the IS arm is widened with it. Over a
// row with `a = 1` and `b` NULL, sqlite3 3.51 answers `SELECT a IS b … UNION ALL SELECT a = b …` with
// 0 and NULL, which is what the generated select reads back.
TEST_CASE("codegen: an IS arm of a compound SELECT is widened with a comparison arm") {
    REQUIRE(generate("SELECT a IS b UNION ALL SELECT a = b;") ==
            "auto rows = storage.select(union_all(select(as_optional(is(&User::a, &User::b))), "
            "select(as_optional(c(&User::a) == &User::b))));");
}

// A compound SELECT hands its rows to the caller the way a plain one does, so its result columns
// carry the same widening — and carry it in every arm at once, since sqlite_orm reads a compound
// back through `std::common_type` of the types the arms come out as. On master every arm went out
// through the subquery generator unwidened, and `SELECT a + 1 FROM users UNION SELECT a * 2 FROM
// users` over a NULL row read back as 0 where sqlite3 3.51 answers NULL.
TEST_CASE("codegen: a compound SELECT widens the result column in every arm") {
    REQUIRE(generate("SELECT a + 1 UNION SELECT a * 2;") ==
            "auto rows = storage.select(union_(select(as_optional(c(&User::a) + 1)), "
            "select(as_optional(c(&User::a) * 2))));");
    REQUIRE(generate("SELECT a + 1 UNION ALL SELECT a * 2;") ==
            "auto rows = storage.select(union_all(select(as_optional(c(&User::a) + 1)), "
            "select(as_optional(c(&User::a) * 2))));");
    REQUIRE(generate("SELECT a + 1 INTERSECT SELECT a * 2;") ==
            "auto rows = storage.select(intersect(select(as_optional(c(&User::a) + 1)), "
            "select(as_optional(c(&User::a) * 2))));");
    REQUIRE(generate("SELECT a + 1 EXCEPT SELECT a * 2;") ==
            "auto rows = storage.select(except(select(as_optional(c(&User::a) + 1)), "
            "select(as_optional(c(&User::a) * 2))));");
    // Three arms, and then the other result types the rule names: a comparison, a `||`, a CAST.
    REQUIRE(generate("SELECT a + 1 UNION SELECT a * 2 UNION SELECT a - 3;") ==
            "auto rows = storage.select(union_(select(as_optional(c(&User::a) + 1)), "
            "select(as_optional(c(&User::a) * 2)), select(as_optional(c(&User::a) - 3))));");
    REQUIRE(generate("SELECT a > 0 UNION SELECT a < 0;") ==
            "auto rows = storage.select(union_(select(as_optional(c(&User::a) > 0)), "
            "select(as_optional(c(&User::a) < 0))));");
    REQUIRE(generate("SELECT a || 'x' UNION SELECT a || 'y';") ==
            "auto rows = storage.select(union_(select(as_optional(c(&User::a) || \"x\")), "
            "select(as_optional(c(&User::a) || \"y\"))));");
    REQUIRE(generate("SELECT CAST(a AS TEXT) UNION SELECT CAST(b AS TEXT);") ==
            "auto rows = storage.select(union_(select(as_optional(cast<std::string>(&User::a))), "
            "select(as_optional(cast<std::string>(&User::b)))));");
    // A JSON arrow is generated as `json_extract<std::string>`, so it shares its type with a `||`;
    // BETWEEN, IN, LIKE and GLOB are conditions typed `bool`, and so is a NOT. Over a NULL row
    // sqlite3 3.51 answers NULL for every one of these compounds.
    REQUIRE(generate("SELECT b -> '$.k' UNION SELECT b || 'x';") ==
            "auto rows = storage.select(union_(select(as_optional(json_extract<std::string>(&User::b, \"$.k\"))), "
            "select(as_optional(c(&User::b) || \"x\"))));");
    REQUIRE(generate("SELECT b ->> '$.k' UNION SELECT b || 'x';") ==
            "auto rows = storage.select(union_(select(as_optional(json_extract<std::string>(&User::b, \"$.k\"))), "
            "select(as_optional(c(&User::b) || \"x\"))));");
    REQUIRE(generate("SELECT a BETWEEN 1 AND 5 UNION SELECT b LIKE 'x%';") ==
            "auto rows = storage.select(union_(select(as_optional(between(&User::a, 1, 5))), "
            "select(as_optional(like(&User::b, \"x%\")))));");
    REQUIRE(generate("SELECT a IN (1, 2) UNION SELECT b GLOB 'x*';") ==
            "auto rows = storage.select(union_(select(as_optional(in(&User::a, {1, 2}))), "
            "select(as_optional(glob(&User::b, \"x*\")))));");
    REQUIRE(generate("SELECT NOT (a > 0) UNION SELECT a < 0;") ==
            "auto rows = storage.select(union_(select(as_optional(not (c(&User::a) > 0))), "
            "select(as_optional(c(&User::a) < 0))));");
    // The outer statement of a `WITH` is read back by the caller too, and is widened there.
    REQUIRE(generate("WITH q AS (SELECT 1 AS a) SELECT a + 1 FROM q UNION SELECT a * 2 FROM q;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto q__a = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= q__a)), "
            "select(union_(select(as_optional(column<cte_0>(q__a) + 1)), "
            "select(as_optional(column<cte_0>(q__a) * 2)))));");
    // Every column of a multi-column compound is decided on its own, and the second one here —
    // a column reference, read back through its field's type — is left as written beside a first
    // one that is widened.
    REQUIRE(generate("SELECT a + 1, a * 2 INTERSECT SELECT a - 1, a / 2;") ==
            "auto rows = storage.select(intersect(select(columns(as_optional(c(&User::a) + 1), "
            "as_optional(c(&User::a) * 2))), select(columns(as_optional(c(&User::a) - 1), "
            "as_optional(c(&User::a) / 2)))));");
    REQUIRE(generate("SELECT a + 1, b UNION SELECT a * 2, b;") ==
            "auto rows = storage.select(union_(select(columns(as_optional(c(&User::a) + 1), &User::b)), "
            "select(columns(as_optional(c(&User::a) * 2), &User::b))));");
}

// The widening needs one common type across the arms, so an arm whose type this layer cannot name
// — a column reference the schema does not declare — leaves the column as written: widening its
// neighbour alone is what may have no common type at all (`std::optional<double>` beside an
// `std::optional<int>`), and the generated code would stop compiling.
TEST_CASE("codegen: a compound SELECT leaves its arms alone without one common result type") {
    REQUIRE(generate("SELECT a + 1 UNION SELECT a;") ==
            "auto rows = storage.select(union_(select(c(&User::a) + 1), select(&User::a)));");
    REQUIRE(generate("SELECT 1 UNION SELECT 2;") == "auto rows = storage.select(union_(select(1), select(2)));");
    // A column that no arm can answer NULL for is left alone too, the way a plain SELECT leaves it.
    REQUIRE(generate("SELECT 1 + 2 UNION SELECT 3 * 4;") ==
            "auto rows = storage.select(union_(select(c(1) + 2), select(c(3) * 4)));");
}

// sqlite_orm reads a compound back through `std::common_type` of its arms, and arms of different
// arithmetic types meet at the widest of them: `a > 1 UNION ALL 1` is the `int` of the literal arm.
// On master such arms were left as written, since an `std::optional<bool>` beside an
// `std::optional<int>` has no common type, and over a NULL `a` the comparison arm read back 0 where
// sqlite3 3.51 answers NULL (card 684). Widening the arms of the common type alone keeps it —
// `bool` beside `std::optional<int>` is `std::optional<int>` — and the NULL of any arm reads back.
TEST_CASE("codegen: a compound SELECT of mixed arithmetic arms widens the arms of the common type") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(c(&T::a) > 1), select(as_optional(1), from<T>())));");
    REQUIRE(lastCode("SELECT 1 FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), select(c(&T::a) > 1)));");
    // `length` is declared `int`, the type of the literal, so both arms move together.
    REQUIRE(lastCode("SELECT length(b) FROM t UNION ALL SELECT 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(length(&T::b))), "
            "select(as_optional(1), from<T>())));");
    REQUIRE(lastCode("SELECT 1 FROM t UNION ALL SELECT length(b) FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), "
            "select(as_optional(length(&T::b)))));");
    // `coalesce` and `likely` are typed as their arguments, `bool` here.
    REQUIRE(lastCode("SELECT coalesce(a > 1, a < 0) FROM t UNION ALL SELECT 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(coalesce(c(&T::a) > 1, c(&T::a) < 0)), "
            "select(as_optional(1), from<T>())));");
    REQUIRE(lastCode("SELECT 1 FROM t UNION ALL SELECT coalesce(a > 1, a < 0) FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), "
            "select(coalesce(c(&T::a) > 1, c(&T::a) < 0))));");
    REQUIRE(lastCode("SELECT likely(a > 1) FROM t UNION ALL SELECT 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(likely(c(&T::a) > 1)), select(as_optional(1), from<T>())));");
    REQUIRE(lastCode("SELECT 1 FROM t UNION ALL SELECT likely(a > 1) FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), select(likely(c(&T::a) > 1))));");
    REQUIRE(lastCode("SELECT unlikely(length(b)) FROM t UNION ALL SELECT likelihood(a > 1, 0.5) FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(unlikely(length(&T::b)))), "
            "select(likelihood(c(&T::a) > 1, 0.5))));");
    // Three arms meet at the `double` of the REAL literal; a negative literal and TRUE are typed as
    // the constants they are generated as.
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT 2.5 FROM t UNION ALL SELECT length(b) FROM t;") ==
            "auto rows = storage.select(union_all(select(c(&T::a) > 1), select(as_optional(2.5), from<T>()), "
            "select(length(&T::b))));");
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION SELECT -3 FROM t;") ==
            "auto rows = storage.select(union_(select(c(&T::a) > 1), select(as_optional(-3), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT TRUE FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(c(&T::a) > 1)), "
            "select(as_optional(true), from<T>())));");
    // `length` meets the `double` of an operator at the `double`, and the `int` arm converts to it.
    REQUIRE(lastCode("SELECT length(b) FROM t UNION ALL SELECT a + 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(length(&T::b)), select(as_optional(c(&T::a) + 1))));");
    // An integer literal past the `int` range is a `long` or a `long long` by platform, which an
    // `int64_t` takes, and so is widened like one (card 711). A column of the nullable field
    // already reads the NULL back and is left as written. So are arms with no common type at all,
    // a `std::string` beside an `int`.
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT 3000000000 FROM t;") ==
            "auto rows = storage.select(union_all(select(c(&T::a) > 1), "
            "select(as_optional(3000000000), from<T>())));");
    REQUIRE(lastCode("SELECT a FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(&T::a), select(c(&T::a) > 1)));");
    REQUIRE(lastCode("SELECT upper(b) FROM t UNION ALL SELECT 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(upper(&T::b)), select(1, from<T>())));");
    // sqlite_orm types `&` as `int` and `+` as `double`: the `double` arm is widened.
    REQUIRE(generate("SELECT a & 1 UNION SELECT a + 1;") ==
            "auto rows = storage.select(union_(select(c(&User::a) & 1), select(as_optional(c(&User::a) + 1))));");
    REQUIRE(generate("SELECT a + 1 UNION SELECT length(a);") ==
            "auto rows = storage.select(union_(select(as_optional(c(&User::a) + 1)), select(length(&User::a))));");
    // Arms of different types that never answer NULL are left alone.
    REQUIRE(lastCode("SELECT a IS 1 FROM t UNION ALL SELECT 2.5 FROM t;") ==
            "auto rows = storage.select(union_all(select(is(&T::a, 1)), select(2.5, from<T>())));");
}

// `is_null` and `is_not_null` are typed `bool` and `count(*)` `int`, as `a IN (1, 7)` and `count(a)`
// are, but the arms went untyped, so the compound was left as written (card 710): `a IS NULL UNION
// ALL length(b)` read the NULL of `length(b)` back as 0, `count(*) UNION ALL a > 1` that of the
// comparison. The arms of the common type are widened; beside a nullable field they stay as written.
TEST_CASE("codegen: a compound SELECT widens the arms beside an IS NULL or a count(*) arm") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT a IS NULL FROM t UNION ALL SELECT length(b) FROM t;") ==
            "auto rows = storage.select(union_all(select(is_null(&T::a)), select(as_optional(length(&T::b)))));");
    REQUIRE(lastCode("SELECT length(b) FROM t UNION ALL SELECT a IS NULL FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(length(&T::b))), select(is_null(&T::a))));");
    REQUIRE(lastCode("SELECT a IS NOT NULL FROM t UNION ALL SELECT length(b) FROM t;") ==
            "auto rows = storage.select(union_all(select(is_not_null(&T::a)), select(as_optional(length(&T::b)))));");
    REQUIRE(lastCode("SELECT count(*) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(count<T>())), select(c(&T::a) > 1)));");
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT count(*) FROM t;") ==
            "auto rows = storage.select(union_all(select(c(&T::a) > 1), select(as_optional(count<T>()))));");
    REQUIRE(lastCode("SELECT count(*) FROM t UNION ALL SELECT length(b) FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(count<T>())), "
            "select(as_optional(length(&T::b)))));");
    REQUIRE(lastCode("SELECT a IS NULL FROM t UNION ALL SELECT a IS NOT NULL FROM t;") ==
            "auto rows = storage.select(union_all(select(is_null(&T::a)), select(is_not_null(&T::a))));");
    REQUIRE(lastCode("SELECT a IS NULL FROM t UNION ALL SELECT a FROM t;") ==
            "auto rows = storage.select(union_all(select(is_null(&T::a)), select(&T::a)));");
    REQUIRE(lastCode("SELECT count(*) FROM t UNION ALL SELECT a FROM t;") ==
            "auto rows = storage.select(union_all(select(count<T>()), select(&T::a)));");
}

// A CASE with no ELSE, or with a NULL branch, answers NULL where it takes no branch, but the arm went
// untyped, so the compound was left as written (card 756): `CASE WHEN a > 1 THEN 1 END UNION ALL x`
// read that NULL back as 0. The arm is typed as the `R` of its `case_<R>`, and the arms of the common
// type are widened; a CASE with an ELSE that holds no NULL leaves the compound as written.
TEST_CASE("codegen: a compound SELECT widens the arms beside a CASE arm that may answer NULL") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                               "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 1 END FROM t UNION ALL SELECT x FROM u;") ==
            "auto rows = storage.select(union_all(select(case_<int>().when(c(&T::a) > 1, then(1)).end()), "
            "select(as_optional(&U::x))));");
    REQUIRE(lastCode("SELECT x FROM u UNION ALL SELECT CASE WHEN a > 1 THEN 1 END FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(&U::x)), "
            "select(case_<int>().when(c(&T::a) > 1, then(1)).end())));");
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 1 ELSE NULL END FROM t UNION ALL SELECT x FROM u;") ==
            "auto rows = storage.select(union_all(select(case_<int>().when(c(&T::a) > 1, "
            "then(1)).else_(nullptr).end()), select(as_optional(&U::x))));");
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 1 END FROM t UNION SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_(select(as_optional(case_<int>().when(c(&T::a) > 1, then(1)).end())), "
            "select(c(&T::a) > 1)));");
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 1.5 END FROM t UNION ALL SELECT x FROM u;") ==
            "auto rows = storage.select(union_all(select(as_optional(case_<double>().when(c(&T::a) > 1, "
            "then(1.5)).end())), select(&U::x)));");
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 'q' END FROM t UNION ALL SELECT y FROM u;") ==
            "auto rows = storage.select(union_all(select(as_optional(case_<std::string>().when(c(&T::a) > 1, "
            "then(\"q\")).end())), select(as_optional(&U::y))));");
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 1 END, b FROM t UNION ALL SELECT x, y FROM u;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(case_<int>().when(c(&T::a) "
            "> 1, then(1)).end())), &T::b)), select(columns(as_optional(&U::x), &U::y))));");
    REQUIRE(lastCode("SELECT CASE WHEN a > 1 THEN 1 ELSE 0 END FROM t UNION ALL SELECT x FROM u;") ==
            "auto rows = storage.select(union_all(select(case_<int>().when(c(&T::a) > 1, then(1)).else_(0).end()), "
            "select(&U::x)));");
}

// A FILTER is read back as the call it filters and a scalar subquery as its one result column, but
// both arms went untyped, so the compound was left as written (card 733): `count(*) FILTER (...)
// UNION ALL a > 1` and `(SELECT count(*) FROM u) UNION ALL a > 1` read the NULL of the comparison
// back as 0. The `int` arms are widened; a `sum(...)` typed `std::unique_ptr` is read through IFNULL
// (card 747).
TEST_CASE("codegen: a compound SELECT widens a FILTER or a scalar subquery arm beside a nullable arm") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                               "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT count(*) FILTER (WHERE a > 1) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(count<T>().filter(where(c(&T::a) > 1)))), "
            "select(c(&T::a) > 1)));");
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT count(*) FILTER (WHERE a > 1) FROM t;") ==
            "auto rows = storage.select(union_all(select(c(&T::a) > 1), "
            "select(as_optional(count<T>().filter(where(c(&T::a) > 1))))));");
    REQUIRE(lastCode("SELECT count(a) FILTER (WHERE a > 1) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(count(&T::a).filter(where(c(&T::a) > 1)))), "
            "select(c(&T::a) > 1)));");
    REQUIRE(
        lastCode("SELECT sum(a) FILTER (WHERE a > 1) FROM t UNION ALL SELECT a > 1 FROM t;") ==
        "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(sum(&T::a).filter(where(c(&T::a) "
        "> 1)), nullptr)), select(ifnull<std::optional<int64_t>>(c(&T::a) > 1, nullptr))));");
    REQUIRE(lastCode("SELECT (SELECT count(*) FROM u) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(select(count<U>())), from<T>()), "
            "select(c(&T::a) > 1)));");
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT (SELECT count(*) FROM u) FROM t;") ==
            "auto rows = storage.select(union_all(select(c(&T::a) > 1), "
            "select(as_optional(select(count<U>())), from<T>())));");
    REQUIRE(lastCode("SELECT (SELECT 1) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(as_optional(select(1)), from<T>()), "
            "select(c(&T::a) > 1)));");
    REQUIRE(lastCode("SELECT (SELECT x FROM u) FROM t UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(select(&U::x)), from<T>()), "
            "select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));");
    // A row id is a `long long` beside the `int64_t` field, and is cast to it.
    REQUIRE(lastCode("SELECT (SELECT rowid FROM u) FROM t UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(select(rowid<U>()))), "
            "from<T>()), select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(lastCode("SELECT (SELECT x FROM u) FROM t UNION ALL SELECT a FROM t;") ==
            "auto rows = storage.select(union_all(select(select(&U::x), from<T>()), select(&T::a)));");
}

// sqlite_orm types `max(x)`, `sum(a)` and a scalar subquery of one as an `std::unique_ptr`, which has
// a common type with no other arm, so `sum(a) FILTER (...) UNION ALL a > 1` and `(SELECT max(x) FROM
// u) UNION ALL a > 1` did not compile (card 747). Every arm not already the `std::optional` of the
// common type of the values is read through `ifnull<std::optional<T>>(expr, nullptr)`; arms of one
// `std::unique_ptr` type — not `sum(a) UNION ALL max(a)`, a `double` and a field — and values of no
// common type are left as written.
TEST_CASE("codegen: a compound SELECT reads a std::unique_ptr arm through ifnull beside another arm") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                               "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT (SELECT max(x) FROM u) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(select(max(&U::x)), nullptr), "
            "from<T>()), select(ifnull<std::optional<int64_t>>(c(&T::a) > 1, nullptr))));");
    REQUIRE(lastCode("SELECT a > 1 FROM t UNION ALL SELECT max(a) FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(c(&T::a) > 1, nullptr)), "
            "select(ifnull<std::optional<int64_t>>(max(&T::a), nullptr))));");
    // The arm `a` is the `std::optional<int64_t>` already and stays as written.
    REQUIRE(lastCode("SELECT sum(a) FROM t UNION ALL SELECT a FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(sum(&T::a), nullptr)), "
            "select(&T::a)));");
    REQUIRE(lastCode("SELECT max(a) FROM t UNION ALL SELECT NULL;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(max(&T::a), nullptr)), "
            "select(ifnull<std::optional<int64_t>>(nullptr, nullptr))));");
    REQUIRE(lastCode("SELECT max(x) FROM u UNION ALL SELECT rowid FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(max(&U::x), nullptr)), "
            "select(ifnull<std::optional<int64_t>>(rowid<T>(), nullptr))));");
    REQUIRE(lastCode("SELECT sum(a) FROM t UNION SELECT 2.5 UNION SELECT a > 1 FROM t ORDER BY 1;") ==
            "auto rows = storage.select(union_(select(ifnull<std::optional<double>>(sum(&T::a), nullptr)), "
            "select(ifnull<std::optional<double>>(2.5, nullptr)), "
            "select(ifnull<std::optional<double>>(c(&T::a) > 1, nullptr), order_by(1))));");
    REQUIRE(lastCode("SELECT max(b) FROM t UNION ALL SELECT b FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<std::string>>(max(&T::b), nullptr)), "
            "select(&T::b)));");
    REQUIRE(
        lastCode("SELECT max(a), a > 1 FROM t UNION ALL SELECT a > 1, 1 FROM t;") ==
        "auto rows = storage.select(union_all(select(columns(ifnull<std::optional<int64_t>>(max(&T::a), nullptr), "
        "c(&T::a) > 1)), select(columns(ifnull<std::optional<int64_t>>(c(&T::a) > 1, nullptr), as_optional(1)))));");
    REQUIRE(lastCode("SELECT max(a) FROM t UNION ALL SELECT min(a) FROM t;") ==
            "auto rows = storage.select(union_all(select(max(&T::a)), select(min(&T::a))));");
    REQUIRE(lastCode("SELECT sum(a) FILTER (WHERE a > 1) FROM t UNION ALL SELECT sum(a) FROM t;") ==
            "auto rows = storage.select(union_all(select(sum(&T::a).filter(where(c(&T::a) > 1))), "
            "select(sum(&T::a))));");
    // `sum` holds a `double` and `max` the field of its column: two `std::unique_ptr` types.
    REQUIRE(lastCode("SELECT sum(a) FROM t UNION ALL SELECT max(a) FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(sum(&T::a), nullptr)), "
            "select(ifnull<std::optional<int64_t>>(max(&T::a), nullptr))));");
    REQUIRE(lastCode("SELECT max(a) FROM t UNION ALL SELECT sum(a) FROM t;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(max(&T::a), nullptr)), "
            "select(ifnull<std::optional<int64_t>>(sum(&T::a), nullptr))));");
    REQUIRE(lastCode("SELECT max(a) FROM t UNION ALL SELECT max(x) FROM u;") ==
            "auto rows = storage.select(union_all(select(ifnull<std::optional<int64_t>>(max(&T::a), nullptr)), "
            "select(ifnull<std::optional<int64_t>>(max(&U::x), nullptr))));");
    REQUIRE(lastCode("SELECT max(b) FROM t UNION ALL SELECT a > 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(max(&T::b)), select(c(&T::a) > 1)));");

    const std::string comment =
        "An arm of a compound is generated as `ifnull<std::optional<T>>(expr, nullptr)`, T the common type "
        "of the values of the arms of that column: sqlite_orm types a call such as `max(x)` or `sum(a)` "
        "as an `std::unique_ptr`, which has a common type with no other arm (`max(x) UNION ALL a > 1`). "
        "IFNULL with a NULL fallback keeps the value and its NULL, and every arm then reads the column "
        "back as the same C++ type.";
    REQUIRE(generateLastOfBatch(schema + "\nSELECT max(a) FROM t UNION ALL SELECT a FROM t;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{2, 8}, 6}});
}

// Arms of several columns are read back as `std::tuple` rows, whose `std::common_type` in C++20 is
// the one row the others convert to: widening each column's own common-type arms may leave none.
// `a > 1, a UNION ALL 1, 5` widening the `1` arm reads `std::tuple<std::optional<int>, int>` beside
// `std::tuple<bool, std::optional<int64_t>>`, neither converting to the other, which compiled on
// master. One arm is widened instead, the row the others convert to without losing a value; with
// none, the columns stay as written, as on master (card 684).
TEST_CASE("codegen: a compound SELECT of several columns widens the arm all its rows convert to") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 1, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), &T::a)), "
            "select(columns(1, 5), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1, b FROM t UNION ALL SELECT 1, 'z' FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), &T::b)), "
            "select(columns(1, \"z\"), from<T>())));");
    REQUIRE(lastCode("SELECT id, a > 1 FROM t UNION ALL SELECT 3, 1 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(&T::id, as_optional(c(&T::a) > 1))), "
            "select(columns(3, 1), from<T>())));");
    // Each column's own common type leaves a row the others convert to: the `int` arm is widened.
    REQUIRE(lastCode("SELECT a > 1, a > 2 FROM t UNION ALL SELECT 1, 2 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(c(&T::a) > 1, c(&T::a) > 2)), "
            "select(columns(as_optional(1), as_optional(2)), from<T>())));");
    REQUIRE(lastCode("SELECT 1, a FROM t UNION ALL SELECT a > 1, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(1), &T::a)), "
            "select(columns(c(&T::a) > 1, 5))));");
    // Three arms: `0` and TRUE are whole as a `bool`, and so is a `bool` arm of its own.
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 0, 5 FROM t UNION ALL SELECT TRUE, a FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), &T::a)), "
            "select(columns(0, 5), from<T>()), select(columns(as_optional(true), &T::a))));");
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 1, 5 FROM t UNION ALL SELECT a > 2, a FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), &T::a)), "
            "select(columns(1, 5), from<T>()), select(columns(as_optional(c(&T::a) > 2), &T::a))));");
    // `5` and `2` read back as a `bool` come back as 1, so no arm is the row to widen: the `bool` arm
    // is cast to the `int` of the others (card 711).
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 5, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(5), 5), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 1, 5 FROM t UNION ALL SELECT 2, a FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(1), 5), from<T>()), select(columns(as_optional(2), &T::a))));");
}

// The `std::tuple` rows of a compound of several columns meet at a row the others convert to, and
// on master that row could narrow a column to `bool`: `a > 1, a UNION ALL -1, 5` read -1 back as 1
// and the NULL of `a > 1` as 0, and `n, a > 1 UNION ALL a > 1, n`, whose rows convert both ways,
// did not compile. Where no arm is a row every arm reads back whole, the narrower arms of the column
// are cast to the widest type of its arms (card 711).
TEST_CASE("codegen: a compound SELECT of several columns casts the arms a common row would narrow") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT, n INTEGER NOT NULL); ";
    const auto lastCode = [&](const std::string& sql) {
        return generateLastOfBatch(schema + sql).code;
    };
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT -1, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(-1), 5), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 2, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(2), 5), from<T>())));");
    // A short hexadecimal literal is an `int` as well.
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 0x1, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(0x1), 5), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 0x7FFFFFFF, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(0x7FFFFFFF), 5), from<T>())));");
    // A hexadecimal literal C++ would make unsigned is generated `static_cast<int64_t>(...)`, an `int64_t`.
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 0x80000000, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
            "&T::a)), select(columns(as_optional(static_cast<int64_t>(0x80000000)), 5), from<T>())));");
    // A literal past `int` written as it is is a `long` or a `long long` by platform, so it is cast to
    // the `int64_t` the `bool` arm is cast to as well.
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 3000000000, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
            "&T::a)), select(columns(as_optional(cast<int64_t>(3000000000)), 5), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT 2.5, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<double>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(2.5), 5), from<T>())));");
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT n, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
            "&T::a)), select(columns(as_optional(&T::n), 5))));");
    REQUIRE(lastCode("SELECT n, a > 1 FROM t UNION ALL SELECT a > 1, n FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(&T::n), "
            "as_optional(cast<int64_t>(c(&T::a) > 1)))), select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
            "as_optional(&T::n)))));");
    // No arm answers NULL in the first column, and still the row the others convert to is the `bool`.
    REQUIRE(lastCode("SELECT n > 5, a FROM t UNION ALL SELECT 2, 5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::n) > 5)), &T::a)), "
            "select(columns(as_optional(2), 5), from<T>())));");
    // A third arm of the narrower type is cast as well, and a row id among the arms once.
    REQUIRE(lastCode("SELECT a > 1, a FROM t UNION ALL SELECT -1, 5 FROM t UNION ALL SELECT a < 3, n FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
            "select(columns(as_optional(-1), 5), from<T>()), "
            "select(columns(as_optional(cast<int>(c(&T::a) < 3)), &T::n))));");
    REQUIRE(lastCode("SELECT rowid, a > 1 FROM t UNION ALL SELECT a > 1, 2.5 FROM t;") ==
            "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(rowid<T>())), "
            "as_optional(cast<double>(c(&T::a) > 1)))), select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
            "as_optional(2.5)))));");

    const std::string comment =
        "An arm of a compound of several columns is generated as `cast<T>(expr)`, T the widest arithmetic "
        "type the arms of that column come out as: sqlite_orm reads the compound back as one "
        "`std::tuple` row that the rows of the other arms convert to, which may hold a narrower type "
        "than some arm (`a > 1, a UNION ALL -1, 5` reads -1 back as the `bool` of the first arm) or "
        "not be there at all (`n, a > 1 UNION ALL a > 1, n`). The CAST only widens: SQLite keeps "
        "the value and its NULL, and every arm then reads the column back as the same C++ type.";
    REQUIRE(generateLastOfBatch(schema + "\nSELECT a > 1, a FROM t UNION ALL SELECT -1, 5 FROM t;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{2, 8}, 5}});
}

// An integer literal past `int` is a `long` or a `long long` by platform and an INTEGER field an
// `int64_t`, which may be the other of the two, so beside the field the literal is cast like a row
// id (card 711).
TEST_CASE("codegen: an integer literal past int beside an INTEGER column of a compound is cast to int64_t") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT, n INTEGER NOT NULL); ";
    REQUIRE(generateLastOfBatch(schema + "SELECT n FROM t UNION ALL SELECT 3000000000 FROM t;").code ==
            "auto rows = storage.select(union_all(select(&T::n), select(cast<int64_t>(3000000000), from<T>())));");
    REQUIRE(generateLastOfBatch(schema + "SELECT n, a FROM t UNION ALL SELECT 3000000000, 5 FROM t;").code ==
            "auto rows = storage.select(union_all(select(columns(&T::n, &T::a)), "
            "select(columns(cast<int64_t>(3000000000), 5), from<T>())));");

    const std::string comment =
        "An integer literal past `int` in an arm of a compound is generated as `cast<int64_t>(literal)` "
        "where another arm reads an INTEGER column in its place: C++ types `3000000000` as a `long` or a "
        "`long long` by platform, and the column as `int64_t`, which is the other of the two on some of "
        "them, and an `std::optional` or an `std::tuple` row of either converts to the other, so the "
        "compound has no common type. A CAST to INTEGER keeps the value, so the CAST names the C++ type "
        "alone.";
    REQUIRE(generateLastOfBatch(schema + "\nSELECT n FROM t UNION ALL SELECT 3000000000 FROM t;").comments ==
            std::vector<CodegenComment>{CodegenComment{comment, SourceLocation{2, 34}, 10}});
}

// A call is typed by the function and its arguments, which this layer does not name, so on master a
// compound of calls was left as written and `SELECT length(a) FROM users UNION SELECT length(a) FROM
// users` read a NULL row back as 0 where sqlite3 3.51 answers NULL. Arms spelling the same
// expression over the same FROM clause are generated as the same code, so they come out as one type
// whatever it is and are widened the way a plain SELECT widens that expression.
TEST_CASE("codegen: a compound SELECT widens a call every arm spells alike") {
    REQUIRE(generate("SELECT length(a) UNION SELECT length(a);") ==
            "auto rows = storage.select(union_(select(as_optional(length(&User::a))), "
            "select(as_optional(length(&User::a)))));");
    REQUIRE(generate("SELECT upper(b) UNION ALL SELECT upper(b);") ==
            "auto rows = storage.select(union_all(select(as_optional(upper(&User::b))), "
            "select(as_optional(upper(&User::b)))));");
    REQUIRE(generate("SELECT instr(b, 'x') INTERSECT SELECT instr(b, 'x');") ==
            "auto rows = storage.select(intersect(select(as_optional(instr(&User::b, \"x\"))), "
            "select(as_optional(instr(&User::b, \"x\")))));");
    REQUIRE(generate("SELECT julianday('now') EXCEPT SELECT julianday('now');") ==
            "auto rows = storage.select(except(select(as_optional(julianday(\"now\"))), "
            "select(as_optional(julianday(\"now\")))));");
    // The clauses after the FROM do not decide the type, and every column is decided on its own.
    REQUIRE(generate("SELECT length(a), b FROM users UNION SELECT length(a), b FROM users WHERE a > 1 "
                     "UNION SELECT length(a), b FROM users;") ==
            "auto rows = storage.select(union_(select(columns(as_optional(length(&Users::a)), &Users::b)), "
            "select(columns(as_optional(length(&Users::a)), &Users::b), where(c(&Users::a) > 1)), "
            "select(columns(as_optional(length(&Users::a)), &Users::b))));");
    // A call sqlite_orm already reads back nullably is left alone, as a plain SELECT leaves it.
    REQUIRE(
        generate("SELECT abs(a) UNION SELECT abs(a);") ==
        "auto rows = storage.select(union_(select(sqlite_orm::abs(&User::a)), select(sqlite_orm::abs(&User::a))));");
    // `length` is declared `int` whatever it reads, so arms differing in its argument or in the FROM
    // clause the argument is read over come out `int` alike and are widened together.
    REQUIRE(generate("SELECT length(a) UNION SELECT length(b);") ==
            "auto rows = storage.select(union_(select(as_optional(length(&User::a))), "
            "select(as_optional(length(&User::b)))));");
    REQUIRE(generate("SELECT length(a) FROM users UNION SELECT length(a) FROM users u;") ==
            "auto rows = storage.select(union_(select(as_optional(length(&Users::a))), "
            "select(as_optional(length(alias_column<alias_a<Users>>(&Users::a))))));");
    // Arms of different types — `int` beside the `double` of an operator — are read back as the
    // `double`, and only that arm is widened: the `int` arm converts to its optional.
    REQUIRE(generate("SELECT length(a) UNION SELECT length(a) + 0;") ==
            "auto rows = storage.select(union_(select(length(&User::a)), select(as_optional(length(&User::a) + 0))));");
}

// A built-in function is declared with the one type it is read back as — `upper` and `date` as
// `std::string`, `round` as `double` — so the arms of a compound agree on the type whatever column
// or table each reads, and on master a compound over different columns was left as written:
// `SELECT upper(b) FROM t UNION ALL SELECT upper(c) FROM t` read a NULL `c` back as "" where
// sqlite3 3.51 answers NULL (card 459). Each arm is typed over its own FROM, and the column is
// widened in every arm, the ones that never answer NULL included, to keep their common type.
TEST_CASE("codegen: a compound SELECT widens a call typed alike over different columns") {
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT, c TEXT); SELECT upper(b) FROM t "
                                "UNION ALL SELECT upper(c) FROM t;")
                .code == "auto rows = storage.select(union_all(select(as_optional(upper(&T::b))), "
                         "select(as_optional(upper(&T::c)))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT); CREATE TABLE u(b TEXT); SELECT upper(b) FROM t "
                                "UNION ALL SELECT upper(b) FROM u;")
                .code == "auto rows = storage.select(union_all(select(as_optional(upper(&T::b))), "
                         "select(as_optional(upper(&U::b)))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT, c TEXT); SELECT upper(b) FROM t "
                                "UNION SELECT lower(c) FROM t;")
                .code == "auto rows = storage.select(union_(select(as_optional(upper(&T::b))), "
                         "select(as_optional(lower(&T::c)))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT NOT NULL, c TEXT); SELECT upper(b) FROM t "
                                "UNION ALL SELECT 'x' || c FROM t;")
                .code == "auto rows = storage.select(union_all(select(as_optional(upper(&T::b))), "
                         "select(as_optional(c(\"x\") || &T::c))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(a REAL, d REAL); SELECT round(a) FROM t "
                                "UNION ALL SELECT round(d, 2) FROM t;")
                .code == "auto rows = storage.select(union_all(select(as_optional(sqlite_orm::round(&T::a))), "
                         "select(as_optional(sqlite_orm::round(&T::d, 2)))));");
    // A call spelled with its result type is typed that type, whatever FROM it reads.
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT); CREATE TABLE u(b TEXT); SELECT nullif(b, 1) FROM t "
                                "UNION ALL SELECT nullif(b, 1) FROM u;")
                .code == "auto rows = storage.select(union_all(select(as_optional(nullif<std::string>(&T::b, 1))), "
                         "select(as_optional(nullif<std::string>(&U::b, 1)))));");
    // No arm answers a NULL, so there is nothing to widen.
    REQUIRE(generate("SELECT upper('a') UNION ALL SELECT lower('b');") ==
            "auto rows = storage.select(union_all(select(upper(\"a\")), select(lower(\"b\"))));");
    // Arms of different types are left alone: widening them could only take away a common type
    // they may have — `std::string` beside `int` has none either way, `std::string` beside the
    // `std::optional<std::string>` of a column has one, and it holds the NULL already.
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT, c TEXT); SELECT upper(b) FROM t "
                                "UNION ALL SELECT length(c) FROM t;")
                .code == "auto rows = storage.select(union_all(select(upper(&T::b)), select(length(&T::c))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT, c TEXT); SELECT upper(b) FROM t "
                                "UNION ALL SELECT c FROM t;")
                .code == "auto rows = storage.select(union_all(select(upper(&T::b)), select(&T::c)));");
    // A call sqlite_orm types as an argument has no type of its own here: `coalesce(b, c)` over
    // two TEXT columns carries the optional of their field, so it is left as a plain SELECT leaves it.
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT, c TEXT); CREATE TABLE u(b TEXT, c TEXT); "
                                "SELECT coalesce(b, c) FROM t UNION ALL SELECT coalesce(b, c) FROM u;")
                .code == "auto rows = storage.select(union_all(select(coalesce(&T::b, &T::c)), "
                         "select(coalesce(&U::b, &U::c))));");
}

// Whether a call needs the widening turns on the type sqlite_orm reads its argument columns back
// as, which only the arm resolves against its own FROM: on master the compound decided it outside
// every arm, resolved no column, took `coalesce<std::string>(&T::b, 1)` for a call sqlite_orm
// types nullably, and a `nullif(b, 1)` compound read a NULL row back as "" where sqlite3 3.51
// answers NULL. Arms spelling the same call over the same FROM now each widen it the way a plain
// SELECT of it is widened.
TEST_CASE("codegen: a compound SELECT widens a call spelled with its result type") {
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT); SELECT coalesce(b, 1) FROM t "
                                "UNION ALL SELECT coalesce(b, 1) FROM t;")
                .code == "auto rows = storage.select(union_all(select(coalesce<std::string>(&T::b, 1)), "
                         "select(coalesce<std::string>(&T::b, 1))));");
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT); SELECT nullif(b, 1) FROM t "
                                "UNION SELECT nullif(b, 1) FROM t;")
                .code == "auto rows = storage.select(union_(select(as_optional(nullif<std::string>(&T::b, 1))), "
                         "select(as_optional(nullif<std::string>(&T::b, 1)))));");
    // A call over two columns of one type carries the optional of their field, as in a plain SELECT.
    REQUIRE(generateLastOfBatch("CREATE TABLE t(b TEXT, c TEXT); SELECT coalesce(b, c) FROM t "
                                "UNION ALL SELECT coalesce(b, c) FROM t;")
                .code == "auto rows = storage.select(union_all(select(coalesce(&T::b, &T::c)), "
                         "select(coalesce(&T::b, &T::c))));");
}

// An arm of a compound SELECT statement is a result column the caller reads back as much as the
// column of a plain SELECT is, so it carries the same reports — on master it carried none of them.
// Arms spelling the same expression say the same thing, which is reported once, at the first arm.
TEST_CASE("codegen: a compound SELECT reports its result columns as a plain SELECT does") {
    REQUIRE(generateFull("SELECT a + 0 UNION ALL SELECT a + 0;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1}});
    REQUIRE(generateFull("SELECT a + 0 UNION SELECT a * 2;").warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"result column computed with `+` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 10},
                               1},
                CodegenWarning{"result column computed with `*` is read back through a double: sqlite_orm "
                               "types `+`, `-`, `*`, `/` and `%` as `double`, so an INTEGER result past "
                               "2^53 comes back rounded (9223372036854775807 reads back as "
                               "9223372036854775808)",
                               SourceLocation{1, 29},
                               1}});
    REQUIRE(generateFull("SELECT json_extract(b, '$.k') UNION ALL SELECT json_extract(b, '$.k');").warnings ==
            std::vector<CodegenWarning>{CodegenWarning{
                "result column taken from JSON_EXTRACT over one path comes back as text: SQLite answers "
                "the value at the path, of whatever storage class the JSON holds, and sqlite_orm deduces "
                "no result type for the call, so it is generated as `json_extract<std::string>(…)` — a "
                "JSON number comes back as its digits. Spell the result type the value at the path has "
                "where it is known",
                SourceLocation{1, 8},
                12}});
    auto result = generateLastOfBatch("CREATE TABLE t(b TEXT); SELECT coalesce(b, 1) FROM t "
                                      "UNION ALL SELECT coalesce(b, 1) FROM t;");
    REQUIRE(result.warnings.size() == 1);
    REQUIRE(result.warnings.at(0).message ==
            "result column computed with `coalesce` comes back as text: sqlite_orm types the call as the common "
            "C++ type of its arguments, and a column typed `std::optional<std::string>` next to an `int` has none, "
            "so the call is generated as `coalesce<std::string>(…)` — a number comes back as its digits. Spell the "
            "result type the call answers with where it is known");
    // A compound standing as a subquery hands its rows to SQL, which reads no C++ type back.
    REQUIRE(generateFull("SELECT a FROM users WHERE a IN (SELECT a + 0 FROM users UNION SELECT a + 0 FROM users);")
                .warnings.empty());
}

// sqlite_orm types the bitwise operators `int`, and a compound is read back through the
// `std::common_type` of its arms, so a compound of bitwise arms read the int64 SQLite computes
// through a 32-bit truncation: `SELECT a | 0 FROM users UNION SELECT a & -1 FROM users` over
// `a = 4294967296` came back as 0 on master, where sqlite3 3.51 answers 4294967296 (card
// 1869499142733039137). The CAST a plain SELECT places changes the C++ type an arm comes out as, so
// it is placed in every arm of the column at once — or, beside an arm of another type, in none.
// Values checked in "runtime: a compound of bitwise arms reads the whole int64 back".
TEST_CASE("codegen: a compound SELECT casts a bitwise result column in every arm") {
    REQUIRE(generate("SELECT a | 0 FROM users UNION SELECT a & -1 FROM users;") ==
            "auto rows = storage.select(union_(select(as_optional(cast<int64_t>(c(&Users::a) | 0))), "
            "select(as_optional(cast<int64_t>(c(&Users::a) & -1)))));");
    REQUIRE(generate("SELECT ~a UNION ALL SELECT a << 1;") ==
            "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(~c(&User::a)))), "
            "select(as_optional(cast<int64_t>(c(&User::a) << 1)))));");
    REQUIRE(generate("SELECT a >> 1 INTERSECT SELECT a >> 1 INTERSECT SELECT a & -1;") ==
            "auto rows = storage.select(intersect(select(as_optional(cast<int64_t>(c(&User::a) >> 1))), "
            "select(as_optional(cast<int64_t>(c(&User::a) >> 1))), "
            "select(as_optional(cast<int64_t>(c(&User::a) & -1)))));");
    // An operator over literals alone needs no `as_optional`, and still needs the CAST.
    REQUIRE(generate("SELECT 9223372036854775807 & -1 UNION SELECT 1 | 2;") ==
            "auto rows = storage.select(union_(select(cast<int64_t>(c(9223372036854775807) & -1)), "
            "select(cast<int64_t>(c(1) | 2))));");
    // Every column is decided on its own: the bitwise one is cast, the arithmetic one beside it is
    // widened to `as_optional` alone.
    REQUIRE(generate("SELECT a & 1, a + 1 UNION SELECT a | 2, a * 2;") ==
            "auto rows = storage.select(union_(select(columns(as_optional(cast<int64_t>(c(&User::a) & 1)), "
            "as_optional(c(&User::a) + 1))), select(columns(as_optional(cast<int64_t>(c(&User::a) | 2)), "
            "as_optional(c(&User::a) * 2)))));");
    // The outer statement of a `WITH` is read back by the caller, and is cast there.
    REQUIRE(generate("WITH q AS (SELECT 1 AS a) SELECT a & 1 FROM q UNION SELECT a | 2 FROM q;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto q__a = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= q__a)), "
            "select(union_(select(as_optional(cast<int64_t>(column<cte_0>(q__a) & 1))), "
            "select(as_optional(cast<int64_t>(column<cte_0>(q__a) | 2))))));");
    // A bitwise arm beside one whose type is not `int` too keeps the type it comes out as: casting
    // it alone is exactly the partial widening the common type may not survive.
    REQUIRE(generate("SELECT a | 0 UNION SELECT a;") ==
            "auto rows = storage.select(union_(select(c(&User::a) | 0), select(&User::a)));");
    // A literal is not cast either, and comes out `int` like the bitwise arm, so the two are
    // widened together.
    REQUIRE(generate("SELECT a | 0 UNION SELECT 1;") ==
            "auto rows = storage.select(union_(select(as_optional(c(&User::a) | 0)), select(as_optional(1))));");
    // A compound standing as a subquery hands its columns to SQL, and nothing there is cast.
    REQUIRE(generate("SELECT id FROM users WHERE a IN (SELECT a & 1 FROM users UNION SELECT a | 2 FROM users);") ==
            "auto rows = storage.select(&Users::id, where(in(&Users::a, union_(select(c(&Users::a) & 1), "
            "select(c(&Users::a) | 2)))));");
}

// The arms share their generator with the subqueries, and a subquery hands its columns to SQL
// itself rather than to the caller: a view body, a CTE, an IN and an INSERT ... SELECT read nothing
// back, so nothing there is widened. The outer statement of a `WITH` is read back, and is.
TEST_CASE("codegen: a compound SELECT standing as a subquery is not widened") {
    REQUIRE(generate("CREATE VIEW v AS SELECT a + 1 FROM users UNION SELECT a * 2 FROM users;") ==
            "struct [[= \"v\"_orm_name]] V {\n"
            "    std::optional<int64_t> column_1;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_view<V>(union_(select(c(&Users::a) + 1), select(c(&Users::a) * 2))));");
    // The raw insert is the one of them that has no form for a compound at all: sqlite_orm's
    // `insert(into<T>(), …)` trips `static_assert(… "Raw insert has invalid arguments")` on one, so
    // the statement stands as a placeholder of its own instead of as code that does not build.
    REQUIRE(generate("INSERT INTO orders SELECT a + 1 FROM users UNION SELECT a * 2 FROM users;") ==
            "/* INSERT ... SELECT: inner SELECT not mapped to sqlite_orm */");
    REQUIRE(generate("SELECT id FROM users WHERE a IN (SELECT a + 1 FROM users UNION SELECT a * 2 FROM users);") ==
            "auto rows = storage.select(&Users::id, where(in(&Users::a, union_(select(c(&Users::a) + 1), "
            "select(c(&Users::a) * 2)))));");
    REQUIRE(generate("WITH q AS (SELECT a + 1 FROM users UNION SELECT a * 2 FROM users) SELECT * FROM q;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(union_(select(c(&Users::a) + 1), select(c(&Users::a) * 2))), "
            "select(asterisk<cte_0>()));");
}

// The alias a column is read under is spelled by `get()` as a string literal, where a backslash
// and a line break in it have to be escaped to stay the name SQLite hands back.
TEST_CASE("codegen: SELECT column alias holding a backslash and a line break") {
    auto result = generateFull("SELECT name AS \"a\\b\nc\" FROM users");
    REQUIRE(result.code == "struct A_b_cAlias : sqlite_orm::alias_tag {\n"
                           "    static const std::string& get() {\n"
                           "        static const std::string res = \"a\\\\b\\nc\";\n"
                           "        return res;\n"
                           "    }\n"
                           "};\n"
                           "auto rows = storage.select(as<A_b_cAlias>(&Users::name));");
}

// `INDEXED BY` and `NOT INDEXED` pick the plan, never the rows, and sqlite_orm has no form for
// either: the statement is generated as the one without the hint — the same code to the
// character — and a warning underlines the clause. Before, the hint stopped the parse, and the
// clauses after it, the WHERE among them, were missing from the code generated.
TEST_CASE("codegen: SELECT FROM a table NOT INDEXED keeps the clauses after it") {
    auto result = generateFull("SELECT name FROM users NOT INDEXED WHERE id > 1 ORDER BY name LIMIT 2");
    REQUIRE(result.code ==
            "auto rows = storage.select(&Users::name, where(c(&Users::id) > 1), order_by(&Users::name), limit(2));");
    REQUIRE(result.code == generate("SELECT name FROM users WHERE id > 1 ORDER BY name LIMIT 2"));
    REQUIRE(result.warnings == std::vector<CodegenWarning>{CodegenWarning{
                                   "NOT INDEXED has no sqlite_orm form; the statement is generated without it and "
                                   "answers the same rows, but SQLite may search the table with an index",
                                   SourceLocation{1, 24},
                                   11}});
}

TEST_CASE("codegen: SELECT FROM an aliased table INDEXED BY an index keeps the WHERE after it") {
    auto result = generateFull("SELECT u.name FROM users AS u INDEXED BY users_id WHERE u.id > 1");
    REQUIRE(result.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::name), "
                           "where(alias_column<alias_a<Users>>(&Users::id) > 1));");
    REQUIRE(result.code == generate("SELECT u.name FROM users AS u WHERE u.id > 1"));
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"INDEXED BY has no sqlite_orm form; the statement is generated without it and answers "
                               "the same rows, but SQLite may plan it without index users_id, and the generated code "
                               "runs where SQLite refuses the statement for an index the table lacks or cannot be "
                               "planned with",
                               SourceLocation{1, 31},
                               19}});
}

TEST_CASE("codegen: an index hint on each side of a join warns once for each") {
    auto result = generateFull(
        "SELECT users.name FROM users NOT INDEXED JOIN posts INDEXED BY posts_user ON users.id = posts.user_id");
    REQUIRE(result.code ==
            "auto rows = storage.select(&Users::name, join<Posts>(on(c(&Users::id) == &Posts::user_id)));");
    REQUIRE(result.code == generate("SELECT users.name FROM users JOIN posts ON users.id = posts.user_id"));
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"NOT INDEXED has no sqlite_orm form; the statement is generated without it and "
                               "answers the same rows, but SQLite may search the table with an index",
                               SourceLocation{1, 30},
                               11},
                CodegenWarning{"INDEXED BY has no sqlite_orm form; the statement is generated without it and answers "
                               "the same rows, but SQLite may plan it without index posts_user, and the generated "
                               "code runs where SQLite refuses the statement for an index the table lacks or cannot "
                               "be planned with",
                               SourceLocation{1, 53},
                               21}});
}

TEST_CASE("codegen: an index hint in a subquery keeps the subquery's WHERE") {
    auto result = generateFull(
        "SELECT name FROM users WHERE id IN (SELECT user_id FROM posts INDEXED BY posts_user WHERE user_id > 1)");
    REQUIRE(result.code == "auto rows = storage.select(&Users::name, from<Users>(), where(in(&Users::id, "
                           "select(&Posts::user_id, where(c(&Posts::user_id) > 1)))));");
    REQUIRE(result.code ==
            generate("SELECT name FROM users WHERE id IN (SELECT user_id FROM posts WHERE user_id > 1)"));
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"INDEXED BY has no sqlite_orm form; the statement is generated without it and answers "
                               "the same rows, but SQLite may plan it without index posts_user, and the generated "
                               "code runs where SQLite refuses the statement for an index the table lacks or cannot "
                               "be planned with",
                               SourceLocation{1, 63},
                               21}});
}

TEST_CASE("codegen: an index hint on a trigger body SELECT keeps its WHERE") {
    auto result = generateFull(
        "CREATE TRIGGER tr AFTER INSERT ON users BEGIN SELECT id FROM posts NOT INDEXED WHERE user_id = NEW.id; END");
    REQUIRE(result.code == "make_trigger(\"tr\", after().insert().on<Users>().begin(select(&Posts::id, "
                           "where(c(&Posts::user_id) == new_(&Users::id)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{CodegenWarning{
                                   "NOT INDEXED has no sqlite_orm form; the statement is generated without it and "
                                   "answers the same rows, but SQLite may search the table with an index",
                                   SourceLocation{1, 68},
                                   11}});
}

// SQLite reads a double-quoted name as a column, and as a string literal where nothing it resolves
// names against declares one — its "double-quoted string" misfeature: sqlite3 3.51.0 answers 'abc'
// for every statement below. The name used to be written a member no struct declares, `&T::abc`,
// at exit 0 and with no warning. A FROM naming no table at all declares nothing, and neither does
// a subquery's FROM, where the query around it does not declare the name either.
TEST_CASE("codegen: SELECT - a double-quoted name no source declares is a string") {
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT \"abc\" FROM t;").code ==
            "auto rows = storage.select(\"abc\", from<T>());");
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT v FROM t WHERE v = \"abc\";").code ==
            "auto rows = storage.select(&T::v, where(c(&T::v) == \"abc\"));");
    REQUIRE(generateLastOfBatch("SELECT \"abc\";").code == "auto rows = storage.select(\"abc\");");
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); CREATE TABLE u (w TEXT); "
                                "SELECT (SELECT \"zz\" FROM u) FROM t;")
                .code == "auto rows = storage.select(select(\"zz\", from<U>()), from<T>());");
}

// What SQLite does resolve stays a column: a name the FROM declares, the one the query around a
// subquery declares, the row id every table has, a result-column alias. A source whose columns the
// batch does not say may declare the name, so a table it never declared leaves the name a column.
TEST_CASE("codegen: SELECT - a double-quoted name SQLite resolves stays a column") {
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT \"v\" FROM t;").code ==
            "auto rows = storage.select(&T::v);");
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); CREATE TABLE u (w TEXT); "
                                "SELECT (SELECT \"v\" FROM u) FROM t;")
                .code == "auto rows = storage.select(select(&T::v, from<U>()), from<T>());");
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT \"rowid\" FROM t;").code ==
            "auto rows = storage.select(rowid<T>());");
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT v AS \"q\" FROM t ORDER BY \"q\";").code ==
            "struct QAlias : sqlite_orm::alias_tag {\n"
            "    static const std::string& get() {\n"
            "        static const std::string res = \"q\";\n"
            "        return res;\n"
            "    }\n"
            "};\n"
            "auto rows = storage.select(as<QAlias>(&T::v), order_by(get<QAlias>()));");
    REQUIRE(generateLastOfBatch("SELECT \"abc\" FROM nowhere;").code == "auto rows = storage.select(&Nowhere::abc);");
}

// A CTE carries the columns its definition names, so a double-quoted name none of them is the
// string SQLite reads it as too — and a CTE has no row id: sqlite3 3.51.0 answers 'abc', 'rowid'
// and 'v' below. The name used to be written `column<cte_0>(&T::abc)`, a member no struct declares
// (card 608). Where a table joins the CTE its row id stays a column, and so does a name the CTE
// declares, by its column list too.
TEST_CASE("codegen: SELECT - a double-quoted name no CTE source declares is a string") {
    constexpr std::string_view schema = "CREATE TABLE t (v INTEGER); ";
    constexpr std::string_view prefix = "using namespace sqlite_orm::literals;\n"
                                        "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v FROM t) SELECT \"abc\" FROM c;").code ==
            std::string(prefix) +
                "auto rows = storage.with(cte<cte_0>().as(select(&T::v)), select(\"abc\", from<cte_0>()));");
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v FROM t) SELECT \"rowid\" FROM c;").code ==
            std::string(prefix) +
                "auto rows = storage.with(cte<cte_0>().as(select(&T::v)), select(\"rowid\", from<cte_0>()));");
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c(x) AS (SELECT v FROM t) SELECT \"v\" FROM c;").code ==
            std::string(prefix) + "constexpr auto c__x = colalias_a{};\n"
                                  "auto rows = storage.with(cte<cte_0>(\"x\").as(select(&T::v >>= c__x)), "
                                  "select(\"v\", from<cte_0>()));");
    REQUIRE(generateLastOfBatch(std::string(schema) +
                                "WITH c AS (SELECT v FROM t) SELECT v FROM t WHERE v = (SELECT \"abc\" FROM c);")
                .code == std::string(prefix) + "auto rows = storage.with(cte<cte_0>().as(select(&T::v)), "
                                               "select(&T::v, from<T>(), where(c(&T::v) == select(\"abc\", "
                                               "from<cte_0>()))));");

    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v FROM t) SELECT \"v\" FROM c;").code ==
            std::string(prefix) +
                "auto rows = storage.with(cte<cte_0>().as(select(&T::v)), select(column<cte_0>(&T::v)));");
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c(x) AS (SELECT v FROM t) SELECT \"x\" FROM c;").code ==
            std::string(prefix) + "constexpr auto c__x = colalias_a{};\n"
                                  "auto rows = storage.with(cte<cte_0>(\"x\").as(select(&T::v >>= c__x)), "
                                  "select(column<cte_0>(c__x)));");
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v FROM t) SELECT \"rowid\" FROM c, t;").code ==
            std::string(prefix) +
                "auto rows = storage.with(cte<cte_0>().as(select(&T::v)), select(rowid<T>(), from<cte_0, T>()));");
}

// SQLite renames a repeated column name of a CTE — the second `v` is `v:1`, the second of `a, A`
// is `A:1` — and sqlite3 3.51.0 answers 10, the column, to `SELECT "v:1"` and `SELECT "a:1"` over
// such a CTE, and the string 'abc' to a name it carries no column of. The CTE names its columns
// that way (card 742), so `"v:1"` reads the second column through the alias it declares, where
// `&T::v_1` named no member (card 608 review). A column list repeating a name is renamed so as well,
// `x, X` to `x, X:1`, where `"x:1"` read `&T::x_1` (card 752).
TEST_CASE("codegen: SELECT - a double-quoted name over a CTE repeating a column name stays a column") {
    constexpr std::string_view schema = "CREATE TABLE t (v INTEGER); ";
    constexpr std::string_view prefix = "using namespace sqlite_orm::literals;\n"
                                        "using cte_0 = decltype(1_ctealias);\n";
    const std::string renamedV = std::string(prefix) + "constexpr auto c__v = colalias_a{};\n"
                                                       "constexpr auto c__v_1 = colalias_b{};\n"
                                                       "auto rows = storage.with(cte<cte_0>(\"v\", \"v:1\").as("
                                                       "select(columns(&T::v >>= c__v, &T::v >>= c__v_1))), ";
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v, v FROM t) SELECT \"v:1\" FROM c;").code ==
            renamedV + "select(column<cte_0>(c__v_1)));");
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v, v FROM t) SELECT \"abc\" FROM c;").code ==
            renamedV + "select(\"abc\", from<cte_0>()));");
    REQUIRE(generateLastOfBatch(std::string(schema) + "WITH c AS (SELECT v AS a, v AS A FROM t) SELECT \"A:1\" FROM c;")
                .code == std::string(prefix) + "constexpr auto c__a = colalias_a{};\n"
                                               "constexpr auto c__a_1 = colalias_b{};\n"
                                               "auto rows = storage.with(cte<cte_0>(\"a\", \"a:1\").as(select("
                                               "columns(&T::v >>= c__a, &T::v >>= c__a_1))), "
                                               "select(column<cte_0>(c__a_1)));");
    REQUIRE(
        generateLastOfBatch(std::string(schema) + "WITH c(x, X) AS (SELECT v, v FROM t) SELECT \"x:1\" FROM c;").code ==
        std::string(prefix) + "constexpr auto c__x = colalias_a{};\n"
                              "constexpr auto c__X_1 = colalias_b{};\n"
                              "auto rows = storage.with(cte<cte_0>(\"x\", \"X:1\").as(select("
                              "columns(&T::v >>= c__x, &T::v >>= c__X_1))), "
                              "select(column<cte_0>(c__X_1)));");
}

// A CTE written as `SELECT *` over a table carries that table's columns, so a double-quoted name
// the table does not declare is the string SQLite reads it as: sqlite3 3.51.0 answers 10 and 11 to
// `'nick' = "nick"` over `c AS (SELECT * FROM orders)`. It used to be written
// `column<cte_0>(&Orders::nick)`, a member `Orders` does not declare (card 632 review); a name the
// table declares stays a column.
TEST_CASE("codegen: SELECT - a double-quoted name a star CTE's table does not declare is a string") {
    constexpr std::string_view schema =
        "CREATE TABLE orders(id INTEGER PRIMARY KEY, user_id INTEGER, title TEXT, name TEXT); ";
    constexpr std::string_view prefix = "using namespace sqlite_orm::literals;\n"
                                        "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(generateLastOfBatch(std::string(schema) +
                                "WITH c AS (SELECT * FROM orders) SELECT id FROM c WHERE 'nick' = \"nick\";")
                .code == std::string(prefix) + "auto rows = storage.with(cte<cte_0>().as(select(asterisk<Orders>())), "
                                               "select(column<cte_0>(&Orders::id), where(c(\"nick\") == \"nick\")));");
    REQUIRE(generateLastOfBatch(std::string(schema) +
                                "WITH c AS (SELECT * FROM orders) SELECT id FROM c WHERE \"title\" = 't1';")
                .code == std::string(prefix) + "auto rows = storage.with(cte<cte_0>().as(select(asterisk<Orders>())), "
                                               "select(column<cte_0>(&Orders::id), "
                                               "where(column<cte_0>(&Orders::title) == \"t1\")));");
}

// Only the double quote carries the misfeature: sqlite3 3.51.0 refuses the same name in backticks
// or in brackets ("no such column: abc"), so the spelling decides and not the lookup alone.
TEST_CASE("codegen: SELECT - a backquoted or bracketed name no source declares stays a column") {
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT `abc` FROM t;").code ==
            "auto rows = storage.select(&T::abc);");
    REQUIRE(generateLastOfBatch("CREATE TABLE t (v TEXT); SELECT [abc] FROM t;").code ==
            "auto rows = storage.select(&T::abc);");
}

TEST_CASE("codegen: column_alias_style cpp20_literal keeps single quotes that are part of the alias") {
    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["column_alias_style"] = "cpp20_literal";
    REQUIRE(generateWithPolicy("SELECT 1 AS \"'b'\"", policy).code ==
            "constexpr orm_column_alias auto b = \"'b'\"_col;\n"
            "auto rows = storage.select(as<b>(1));");
}

// sqlite_orm names the row id of a table as it was spelled — `rowid<T>()`, `oid<T>()`,
// `_rowid_<T>()` — and the struct declares no member of it. `SELECT rowid FROM users` came out
// `&Users::rowid`, which does not compile (card 631). Such a form is no operator argument and has no
// `operator!`, so an operator over it wraps it in `c(…)`; a predicate, the IS family and a NOT, which
// take no `c(…)` there, get a CAST to INTEGER. A table declaring a column of that name, or one the
// batch says nothing of, keeps the column.
TEST_CASE("codegen: a row id no column declares is rowid<T>(), oid<T>() or _rowid_<T>()") {
    const std::string schema = "CREATE TABLE users(a TEXT, nick TEXT); CREATE TABLE k(id INTEGER PRIMARY KEY, a TEXT); "
                               "CREATE TABLE w(x TEXT PRIMARY KEY) WITHOUT ROWID;\n";
    REQUIRE(generateLastOfBatch(schema + "SELECT rowid FROM users").code ==
            "auto rows = storage.select(rowid<Users>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT oid, _rowid_, \"ROWID\" FROM users").code ==
            "auto rows = storage.select(columns(oid<Users>(), _rowid_<Users>(), rowid<Users>()));");
    REQUIRE(generateLastOfBatch(schema + "SELECT rowid, a FROM k").code ==
            "auto rows = storage.select(columns(rowid<K>(), &K::a));");
    REQUIRE(generateLastOfBatch(schema + "SELECT a FROM users WHERE rowid > 1 ORDER BY rowid DESC").code ==
            "auto rows = storage.select(&Users::a, where(c(rowid<Users>()) > 1), order_by(rowid<Users>()).desc());");
    REQUIRE(generateLastOfBatch(schema + "SELECT a FROM users WHERE rowid AND nick").code ==
            "auto rows = storage.select(&Users::a, where(c(rowid<Users>()) and &Users::nick));");
    REQUIRE(generateLastOfBatch(schema + "SELECT 1 FROM users WHERE NOT rowid").code ==
            "auto rows = storage.select(1, where(not cast<int64_t>(rowid<Users>())));");
    REQUIRE(generateLastOfBatch(schema + "SELECT a FROM users WHERE rowid IS 1").code ==
            "auto rows = storage.select(&Users::a, where(is(cast<int64_t>(rowid<Users>()), 1)));");
    REQUIRE(generateLastOfBatch(schema + "SELECT a FROM users WHERE 1 IS NOT oid").code ==
            "auto rows = storage.select(&Users::a, where(is_not(1, cast<int64_t>(oid<Users>()))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT _rowid_ IS DISTINCT FROM 1 FROM users").code ==
            "auto rows = storage.select(is_distinct_from(cast<int64_t>(_rowid_<Users>()), 1));");
    REQUIRE(generateLastOfBatch(schema + "SELECT rowid FROM w, users").code ==
            "auto rows = storage.select(rowid<Users>(), from<W>(), cross_join<Users>());");
    REQUIRE(generateLastOfBatch(schema + "SELECT users.rowid FROM users JOIN k ON k.id = users.rowid").code ==
            "auto rows = storage.select(rowid<Users>(), join<K>(on(c(&K::id) == rowid<Users>())));");
    REQUIRE(generateLastOfBatch(schema + "SELECT a FROM users WHERE EXISTS (SELECT 1 FROM w WHERE w.x = users.rowid)")
                .code == "auto rows = storage.select(&Users::a, from<Users>(), where(exists(select(1, from<W>(), "
                         "where(c(&W::x) == rowid<Users>())))));");
    REQUIRE(generateLastOfBatch(schema + "SELECT a FROM users WHERE rowid IN (1, 2) OR rowid OR nick").code ==
            "auto rows = storage.select(&Users::a, where(in(cast<int64_t>(rowid<Users>()), {1, 2}) or rowid<Users>() "
            "or &Users::nick));");
    REQUIRE(generateLastOfBatch(schema + "SELECT rowid FROM users UNION SELECT oid FROM k").code ==
            "auto rows = storage.select(union_(select(rowid<Users>()), select(oid<K>())));");
    REQUIRE(generateLastOfBatch("CREATE TABLE r(rowid TEXT); SELECT rowid FROM r").code ==
            "auto rows = storage.select(&R::rowid);");
    REQUIRE(generate("SELECT rowid FROM nowhere") == "auto rows = storage.select(&Nowhere::rowid);");

    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["column_ref_style"] = "column_pointer";
    const auto columnPointers = processMultiSql(schema + "SELECT a FROM users WHERE rowid > 1", &policy);
    REQUIRE(columnPointers.back().codegen.code ==
            "auto rows = storage.select(column<Users>(&Users::a), where(c(rowid<Users>()) > 1));");
}

// sqlite_orm has no row id of a table alias: `alias_column<A>()` takes a member of the struct alone,
// and `rowid<A>()` writes no alias for SQLite to resolve. Over a rowid alias (`id INTEGER PRIMARY
// KEY`) its member holds the same value; with none, the plain table's row id is written and warned
// of. `u.rowid` under `AS u` came out `alias_column<alias_a<Users>>(&Users::rowid)` (card 631).
TEST_CASE("codegen: a row id of an aliased source") {
    const std::string schema =
        "CREATE TABLE users(a TEXT, nick TEXT); CREATE TABLE k(id INTEGER PRIMARY KEY, a TEXT);\n";
    const auto qualified = generateLastOfBatch(schema + "SELECT u.oid FROM k AS u");
    REQUIRE(qualified.code == "auto rows = storage.select(alias_column<alias_a<K>>(&K::id));");
    REQUIRE(qualified.warnings.empty());
    const auto bare = generateLastOfBatch(schema + "SELECT a FROM k AS u WHERE _rowid_ > 1");
    REQUIRE(bare.code == "auto rows = storage.select(alias_column<alias_a<K>>(&K::a), "
                         "where(c(alias_column<alias_a<K>>(&K::id)) > 1));");
    REQUIRE(bare.warnings.empty());
    const auto noAlias = generateLastOfBatch(schema + "SELECT u.rowid FROM users AS u");
    REQUIRE(noAlias.code == "auto rows = storage.select(rowid<Users>());");
    REQUIRE(noAlias.warnings == std::vector<CodegenWarning>{
                                    CodegenWarning{"sqlite_orm has no row id of a table alias: u.rowid is written as "
                                                   "rowid<Users>() of plain table users, which sqlite_orm reads as "
                                                   "a source of its own beside the alias",
                                                   SourceLocation{2, 8},
                                                   7}});
    const auto beside = [](std::string_view written, SourceLocation location, size_t length) {
        return std::vector<CodegenWarning>{CodegenWarning{
            "sqlite_orm has no row id of a table alias: " + std::string(written) +
                " is written as rowid<Users>() of plain table users, which sqlite_orm reads as a source of its own "
                "beside the alias",
            location,
            length}};
    };
    // Under a NOT the CAST keeps the table where sqlite_orm's walker sees it: the FROM it infers
    // reads `"users", "users" "a"`, the source the warning tells of.
    const auto notQualified = generateLastOfBatch(schema + "SELECT a FROM users AS u WHERE NOT u.rowid");
    REQUIRE(notQualified.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), "
                                 "where(not cast<int64_t>(rowid<Users>())));");
    REQUIRE(notQualified.warnings == beside("u.rowid", SourceLocation{2, 36}, 7));
    const auto notBare = generateLastOfBatch(schema + "SELECT a FROM users u WHERE NOT rowid");
    REQUIRE(notBare.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), "
                            "where(not cast<int64_t>(rowid<Users>())));");
    REQUIRE(notBare.warnings == beside("rowid", SourceLocation{2, 33}, 5));
    // A FROM written out names the plain table after its sources, as the inferred one does.
    const auto counted = generateLastOfBatch(schema + "SELECT count(*), u.rowid FROM users AS u");
    REQUIRE(counted.code == "auto rows = storage.select(columns(count<alias_a<Users>>(), rowid<Users>()), "
                            "from<alias_a<Users>, Users>());");
    REQUIRE(counted.warnings == beside("u.rowid", SourceLocation{2, 18}, 7));
    const auto listed = generateLastOfBatch(schema + "SELECT u.rowid FROM users u, k v");
    REQUIRE(listed.code == "auto rows = storage.select(rowid<Users>(), from<alias_a<Users>, alias_b<K>, Users>());");
    REQUIRE(listed.warnings == beside("u.rowid", SourceLocation{2, 8}, 7));
    // SQLite resolves the plain table's row id to the nearest query, from the one it is written in
    // outward, whose FROM reads that table. A subquery writes a FROM of its own and the enclosing
    // query pins one naming the alias alone: no FROM reads the plain table, and SQLite refuses the
    // statement.
    const auto correlated =
        generateLastOfBatch(schema + "SELECT a FROM users u WHERE EXISTS (SELECT 1 FROM k WHERE k.id = u.rowid)");
    REQUIRE(correlated.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), "
                               "from<alias_a<Users>>(), where(exists(select(1, from<K>(), where(c(&K::id) == "
                               "rowid<Users>())))));");
    REQUIRE(correlated.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"sqlite_orm has no row id of a table alias: u.rowid is written as rowid<Users>() of "
                               "plain table users, which no FROM of the statement reads, and SQLite refuses the "
                               "statement",
                               SourceLocation{2, 66},
                               7}});
    // A subquery reading the plain table itself reads the row id there: the search for duplicates
    // compares a row id of its own row with itself and finds none.
    const auto captured = generateLastOfBatch(
        schema + "SELECT a FROM users u WHERE EXISTS (SELECT 1 FROM users WHERE users.a = u.a AND users.rowid < "
                 "u.rowid)");
    REQUIRE(captured.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), "
                             "from<alias_a<Users>>(), where(exists(select(1, from<Users>(), where(c(&Users::a) == "
                             "alias_column<alias_a<Users>>(&Users::a) and c(rowid<Users>()) < rowid<Users>())))));");
    REQUIRE(captured.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{"sqlite_orm has no row id of a table alias: u.rowid is written as rowid<Users>() of "
                               "plain table users, which the FROM of the subquery it is written in reads, so it is "
                               "the row id of that subquery's users, not of the alias",
                               SourceLocation{2, 95},
                               7}});
    // The enclosing query reads the plain table for a row id of its own, whichever of the two is
    // written first.
    const auto outerReadFirst = generateLastOfBatch(
        schema + "SELECT a, rowid FROM users u WHERE EXISTS (SELECT 1 FROM k WHERE k.id = u.rowid)");
    REQUIRE(outerReadFirst.code == "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::a), "
                                   "rowid<Users>()), where(exists(select(1, from<K>(), where(c(&K::id) == "
                                   "rowid<Users>())))));");
    REQUIRE(outerReadFirst.warnings ==
            std::vector<CodegenWarning>{beside("rowid", SourceLocation{2, 11}, 5).front(),
                                        beside("u.rowid", SourceLocation{2, 73}, 7).front()});
    const auto outerReadLast = generateLastOfBatch(
        schema + "SELECT a FROM users u WHERE EXISTS (SELECT 1 FROM k WHERE k.id = u.rowid) ORDER BY rowid");
    REQUIRE(outerReadLast.code == "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), "
                                  "where(exists(select(1, from<K>(), where(c(&K::id) == rowid<Users>())))), "
                                  "order_by(rowid<Users>()));");
    REQUIRE(outerReadLast.warnings == std::vector<CodegenWarning>{beside("u.rowid", SourceLocation{2, 66}, 7).front(),
                                                                  beside("rowid", SourceLocation{2, 84}, 5).front()});
    // The plain table a subquery's FROM gets for the row id of its alias is the nearer one to a
    // reference of the subquery to that table of an enclosing query, too: the DELETE compares a row
    // id of the subquery's row with itself and removes nothing.
    const auto pinned = generateLastOfBatch(
        schema +
        "DELETE FROM users WHERE EXISTS (SELECT 1 FROM users x WHERE x.a = users.a AND x.rowid < users.rowid)");
    REQUIRE(pinned.code == "storage.remove_all<Users>(where(exists(select(1, where(alias_column<alias_a<Users>>("
                           "&Users::a) == &Users::a and c(rowid<Users>()) < rowid<Users>())))));");
    REQUIRE(pinned.warnings == std::vector<CodegenWarning>{CodegenWarning{
                                   "sqlite_orm has no row id of a table alias: x.rowid is written as rowid<Users>() of "
                                   "plain table users, which sqlite_orm reads as a source of its own beside the alias, "
                                   "and a reference of the subquery to the row of an enclosing query reads this source "
                                   "in its place",
                                   SourceLocation{2, 79},
                                   7}});
}
