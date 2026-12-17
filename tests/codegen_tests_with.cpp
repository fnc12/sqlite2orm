#include "codegen_tests_common.hpp"

TEST_CASE("codegen: WITH … INSERT uses storage.with") {
    REQUIRE(generate("WITH c AS (SELECT 1) INSERT INTO users (id) VALUES (1);") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "storage.with(cte<cte_0>().as(select(1)), "
            "insert(into<Users>(), columns(&Users::id), values(std::make_tuple(1))));");
}

TEST_CASE("codegen: WITH … SELECT single CTE FROM uses column<cte_0> for bare column") {
    REQUIRE(generate("WITH c AS (SELECT 1 AS a) SELECT a FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__a = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\").as(select(1 >>= c__a)), select(column<cte_0>(c__a)));");
}

TEST_CASE("codegen: WITH RECURSIVE … UNION ALL arm with LIMIT still uses with_recursive") {
    REQUIRE(generate("WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt LIMIT 1000000) SELECT x FROM "
                     "cnt;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto cnt__x = colalias_a{};\n"
            "auto rows = storage.with_recursive(cte<cte_0>(\"x\").as(union_all(select(1 >>= cnt__x), "
            "select(column<cte_0>(cnt__x) + 1, limit(1000000)))), select(column<cte_0>(cnt__x)));");
}

TEST_CASE("codegen: WITH single-CTE SELECT does not emit synthetic struct Cnt in prefix") {
    REQUIRE(prefixFor("WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt LIMIT 1000000) SELECT x "
                      "FROM cnt;") == "");
}

TEST_CASE("codegen: WITH single CTE exposes with_cte_style decision point") {
    constexpr std::string_view sql = "WITH RECURSIVE cnt(x) AS (SELECT 1) SELECT x FROM cnt;";

    CodeGenPolicy polIndexed;
    polIndexed.chosenAlternativeValueByCategory["with_cte_style"] = "indexed_typedef";
    CodeGenPolicy polLegacy;
    polLegacy.chosenAlternativeValueByCategory["with_cte_style"] = "legacy_colalias";
    CodeGenPolicy polCpp20;
    polCpp20.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";

    const std::string codeIndexed = generateWithPolicySuppressWithCteDp(sql, polIndexed).code;
    const std::string codeLegacy = generateWithPolicySuppressWithCteDp(sql, polLegacy).code;
    const std::string codeCpp20 = generateWithPolicySuppressWithCteDp(sql, polCpp20).code;

    const CodeGenResult expected{
        codeIndexed,
        {DecisionPoint{
            1,
            "with_cte_style",
            "indexed_typedef",
            codeIndexed,
            // options lists every applicable style (the chosen "indexed_typedef" included).
            {Option{"indexed_typedef", codeIndexed, "using cte_N + column<cte_N>(\"col\") (default sqlite2orm style)"},
             Option{"legacy_colalias", codeLegacy, "using typedef from SQL CTE name + colalias_a… + column<T>(var)"},
             Option{"cpp20_monikers",
                    codeCpp20,
                    "constexpr orm_cte_moniker / orm_table_alias + operator->* (C++20 sqlite_orm)",
                    false,
                    {},
                    20}}}},
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"},
        {},
        {}};

    REQUIRE(generateFull(sql) == expected);
}

TEST_CASE("codegen: with_cte_style legacy_colalias") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "legacy_colalias";
    CodeGenResult codeGenResult = generateWithPolicy(
        "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt LIMIT 999) SELECT x FROM cnt;",
        pol);
    const std::string expected = "using namespace sqlite_orm::literals;\n"
                                 "using cnt = decltype(1_ctealias);\n"
                                 "constexpr auto cnt_x = colalias_a{};\n"
                                 "auto rows = storage.with_recursive(cte<cnt>(\"x\").as(union_all(select(1 >>= cnt_x), "
                                 "select(column<cnt>(cnt_x) + 1, limit(999)))), select(column<cnt>(cnt_x)));";
    REQUIRE(codeGenResult.code == expected);
}

TEST_CASE("codegen: with_cte_style cpp20_monikers") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    CodeGenResult codeGenResult = generateWithPolicy(
        "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt LIMIT 999) SELECT x FROM cnt;",
        pol);
    const std::string expected = "using namespace sqlite_orm::literals;\n"
                                 "constexpr orm_cte_moniker auto cnt_cte = \"cnt\"_cte;\n"
                                 "constexpr orm_column_alias auto cnt__x = \"x\"_col;\n"
                                 "auto rows = storage.with_recursive(cnt_cte(cnt__x).as(union_all(select(1), "
                                 "select(cnt_cte->*cnt__x + 1, limit(999)))), select(cnt_cte->*cnt__x));";
    REQUIRE(codeGenResult.code == expected);
}

TEST_CASE("codegen: WITH RECURSIVE comma-join CTE skips cross_join and uses alias + member pointers") {
    auto result = generate("WITH RECURSIVE chain AS("
                           "SELECT * FROM org WHERE name = 'Fred' "
                           "UNION ALL "
                           "SELECT parent.* FROM org parent, chain WHERE parent.name = chain.boss"
                           ") SELECT name FROM chain;");
    REQUIRE(result == "using namespace sqlite_orm::literals;\n"
                      "using cte_0 = decltype(1_ctealias);\n"
                      "auto rows = storage.with_recursive("
                      "cte<cte_0>().as(union_all("
                      "select(asterisk<Org>(), where(c(&Org::name) == \"Fred\")), "
                      "select(asterisk<alias_a<Org>>(), where(alias_column<alias_a<Org>>(&Org::name) == "
                      "column<cte_0>(&Org::boss))))), "
                      "select(column<cte_0>(&Org::name)));");
}

TEST_CASE("codegen: WITH CTE column refs use member pointers when base struct known") {
    auto result = generate("WITH c AS (SELECT name, id FROM users WHERE id > 0) SELECT c.name FROM c;");
    REQUIRE(result == "using namespace sqlite_orm::literals;\n"
                      "using cte_0 = decltype(1_ctealias);\n"
                      "auto rows = storage.with("
                      "cte<cte_0>().as(select(columns(&Users::name, &Users::id), where(c(&Users::id) > 0))), "
                      "select(column<cte_0>(&Users::name)));");
}

TEST_CASE("codegen: WITH RECURSIVE cpp20_monikers with table alias and member pointers") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    CodeGenResult codeGenResult =
        generateWithPolicy("WITH RECURSIVE chain AS("
                           "SELECT * FROM org WHERE name = 'Fred' "
                           "UNION ALL "
                           "SELECT parent.* FROM org parent, chain WHERE parent.name = chain.boss"
                           ") SELECT name FROM chain;",
                           pol);
    REQUIRE(codeGenResult.code == "using namespace sqlite_orm::literals;\n"
                                  "constexpr orm_cte_moniker auto chain_cte = \"chain\"_cte;\n"
                                  "constexpr orm_table_alias auto parent = \"parent\"_alias.for_<Org>();\n"
                                  "auto rows = storage.with_recursive("
                                  "chain_cte().as(union_all("
                                  "select(asterisk<Org>(), where(c(&Org::name) == \"Fred\")), "
                                  "select(asterisk<parent>(), where(parent->*&Org::name == chain_cte->*&Org::boss)))), "
                                  "select(chain_cte->*&Org::name));");
}

TEST_CASE("codegen: WITH no column list still offers cpp20_monikers as alternative") {
    constexpr std::string_view sql = "WITH RECURSIVE chain AS("
                                     "SELECT * FROM org WHERE name = 'Fred' "
                                     "UNION ALL "
                                     "SELECT parent.* FROM org parent, chain WHERE parent.name = chain.boss"
                                     ") SELECT name FROM chain;";
    auto result = generateFull(sql);
    bool hasCpp20 = false;
    for (const auto& dp: result.decisionPoints) {
        if (dp.category == "with_cte_style") {
            for (const auto& alt: dp.options) {
                if (alt.value == "cpp20_monikers") {
                    hasCpp20 = true;
                }
            }
        }
    }
    REQUIRE(hasCpp20);
}

TEST_CASE("codegen: WITH single-quoted table names in FROM and column refs") {
    auto result = generate("WITH cte_1(\"n\") AS(SELECT 'Alice' UNION SELECT 'org'.\"name\" FROM 'cte_1', 'org' "
                           "WHERE('org'.\"boss\" = 'cte_1'.\"n\")) "
                           "SELECT AVG('org'.\"height\") FROM 'org' "
                           "WHERE(\"name\" IN(SELECT 'cte_1'.\"n\" FROM 'cte_1'))");
    REQUIRE(result.find("storage.with") != std::string::npos);
    REQUIRE(result.find("column<cte_0>(cte_1__n)") != std::string::npos);
}

TEST_CASE("codegen: WITH RECURSIVE multi-CTE with JOIN USING between CTEs") {
    REQUIRE(generate("WITH RECURSIVE "
                     "parent_of(name, parent) AS "
                     "(SELECT name, mom FROM family UNION SELECT name, dad FROM family), "
                     "ancestor_of_alice(name) AS "
                     "(SELECT parent FROM parent_of WHERE name = 'Alice' "
                     "UNION ALL "
                     "SELECT parent FROM parent_of JOIN ancestor_of_alice USING(name)) "
                     "SELECT family.name FROM ancestor_of_alice, family "
                     "WHERE ancestor_of_alice.name = family.name "
                     "AND died IS NULL "
                     "ORDER BY born;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "constexpr auto parent_of__name = colalias_a{};\n"
            "constexpr auto parent_of__parent = colalias_b{};\n"
            "constexpr auto ancestor_of_alice__name = colalias_c{};\n"
            "auto rows = storage.with_recursive("
            "std::make_tuple("
            "cte<cte_0>(\"name\", \"parent\").as("
            "union_("
            "select(columns(&Family::name >>= parent_of__name, &Family::mom >>= parent_of__parent)), "
            "select(columns(&Family::name, &Family::dad)))), "
            "cte<cte_1>(\"name\").as("
            "union_all("
            "select(column<cte_0>(parent_of__parent) >>= ancestor_of_alice__name, "
            "where(column<cte_0>(parent_of__name) == \"Alice\")), "
            "select(column<cte_0>(parent_of__parent), "
            "join<cte_1>(using_(column<cte_0>(parent_of__name))))))), "
            "select(&Family::name, "
            "where(column<cte_1>(ancestor_of_alice__name) == &Family::name and is_null(&Family::died)), "
            "order_by(&Family::born)));");
}

TEST_CASE("codegen: CTE explicit column resolved as colalias, not string literal") {
    REQUIRE(generate("WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt LIMIT 1000000) "
                     "SELECT x FROM cnt;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto cnt__x = colalias_a{};\n"
            "auto rows = storage.with_recursive("
            "cte<cte_0>(\"x\").as("
            "union_all(select(1 >>= cnt__x), select(column<cte_0>(cnt__x) + 1, limit(1000000)))), "
            "select(column<cte_0>(cnt__x)));");
}

TEST_CASE("codegen: outer SELECT with CTE+real table resolves bare columns to real table") {
    REQUIRE(generate("WITH c(val) AS (SELECT 1) SELECT name FROM c, users WHERE c.val = id;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__val = colalias_a{};\n"
            "auto rows = storage.with("
            "cte<cte_0>(\"val\").as(select(1 >>= c__val)), "
            "select(&Users::name, "
            "where(column<cte_0>(c__val) == &Users::id)));");
}

TEST_CASE("codegen: SELECT from single-quoted table is same as double-quoted") {
    auto resultSingleQuote = generate("SELECT \"name\" FROM 'users'");
    auto resultDoubleQuote = generate("SELECT \"name\" FROM \"users\"");
    REQUIRE(resultSingleQuote == resultDoubleQuote);
}

TEST_CASE("codegen: aggregate FILTER (WHERE) without OVER") {
    REQUIRE(generate("SELECT count(*) FILTER (WHERE id > 0) FROM users;") ==
            "auto rows = storage.select(count<Users>().filter(where(c(&Users::id) > 0)));");
}

// FILTER with no `(WHERE …)` after it is the column's alias, as SQLite 3.51.0 reads it, not a clause
// it fails to finish.
TEST_CASE("codegen: FILTER after count(*) is an implicit alias") {
    REQUIRE(generate("SELECT count(*) FILTER FROM users;") ==
            "struct FILTERAlias : sqlite_orm::alias_tag {\n"
            "    static const std::string& get() {\n"
            "        static const std::string res = \"FILTER\";\n"
            "        return res;\n"
            "    }\n"
            "};\n"
            "auto rows = storage.select(as<FILTERAlias>(count<Users>()));");
}

// sqlite_orm puts `filter()` on the aggregate function calls and on `count_asterisk_t` only, so a
// FILTER over a window function names a call the library does not declare. The expressibility gate
// refuses it: nothing is generated, and the warning underlines the call. SQLite refuses the same
// thing at prepare — `FILTER clause may only be used with aggregate window functions` — but stores
// a trigger or a view that holds one (checked against sqlite3 3.51.0), which is how such a call
// reaches codegen at all.
TEST_CASE("codegen: a FILTER over a window function is not generated") {
    const auto result = generateFull("SELECT row_number() FILTER (WHERE id > 0) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"row_number() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a "
                 "FILTER, so there is no form to generate the call as. SQLite refuses the same call — FILTER clause "
                 "may only be used with aggregate window functions — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 42},
                {kStatementNotGenerated}});
}

// The registry records one overload per argument count sqlite_orm declares for every window
// function and for a MATCH in its function spelling — none for `row_number` and the other ranking
// functions, one for `ntile`, `first_value` and `last_value`, one to three for `lag` and `lead`,
// two for `nth_value` and `match` — so a call written with any other count matches no overload and
// the gate refuses it. SQLite refuses the same call at prepare — `wrong number of arguments to
// function` — but stores a trigger or a view that holds one (checked against sqlite3 3.51.0), so
// it reaches codegen from `--db` all the same, and what the consumer gets is the underlined
// warning rather than a header that cannot be built.
TEST_CASE("codegen: a window function taking no argument called with one is not generated") {
    const auto result = generateFull("SELECT row_number(id) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"row_number() takes no argument in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function row_number() — but stores a trigger or a view holding it",
             SourceLocation{1, 8},
             22},
            {kStatementNotGenerated}});
}

TEST_CASE("codegen: a window function called with too few arguments is not generated") {
    const auto result = generateFull("SELECT lag() OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"lag() takes 1 to 3 arguments in sqlite_orm, and the call is written with 0 arguments: the library "
                 "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the "
                 "same call — wrong number of arguments to function lag() — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 13},
                {kStatementNotGenerated}});
}

TEST_CASE("codegen: a window function called with too many arguments is not generated") {
    const auto result = generateFull("SELECT lag(id, 1, 0, 9) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"lag() takes 1 to 3 arguments in sqlite_orm, and the call is written with 4 arguments: the library "
                 "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the "
                 "same call — wrong number of arguments to function lag() — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 24},
                {kStatementNotGenerated}});
}

// A star is no argument list SQLite counts: `ntile(*)` is refused exactly as `ntile()` is, while
// `row_number(*)` is accepted exactly as `row_number()` is and generates the same call.
TEST_CASE("codegen: a star counts as no argument for a window function") {
    const auto starred = generateFull("SELECT ntile(*) OVER () FROM users;");
    REQUIRE(starred.code.empty());
    REQUIRE(starred.warnings ==
            std::vector<CodegenWarning>{
                {"ntile() takes 1 argument in sqlite_orm, and the call is written with a star, which counts as none: "
                 "the library declares no overload for that many, so there is no form to generate the call as. SQLite "
                 "refuses the same call — wrong number of arguments to function ntile() — but stores a trigger or a "
                 "view holding it",
                 SourceLocation{1, 8},
                 16},
                {kStatementNotGenerated}});

    const auto nullary = generateFull("SELECT row_number(*) OVER () FROM users;");
    REQUIRE(nullary.code == "auto rows = storage.select(row_number().over(), from<Users>());");
    REQUIRE(nullary.warnings == std::vector<CodegenWarning>{});
}

// The message spells the name as written, the way SQLite spells it in its own error.
TEST_CASE("codegen: the arity refusal spells the function name as written") {
    const auto result = generateFull("SELECT RoW_NumBer(id) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"RoW_NumBer() takes no argument in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function RoW_NumBer() — but stores a trigger or a view holding it",
             SourceLocation{1, 8},
             22},
            {kStatementNotGenerated}});
}

// MATCH spelled as a function is the same family: `match_t` is built by the two-argument factory
// only, and SQLite takes the call with two arguments and no other.
TEST_CASE("codegen: a function-spelled MATCH with one argument is not generated") {
    const auto result = generateFull("SELECT match(name) FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"match() takes 2 arguments in sqlite_orm, and the call is written with 1 argument: the library declares "
             "no overload for that many, so there is no form to generate the call as. SQLite refuses the same call — "
             "wrong number of arguments to function match() — but stores a trigger or a view holding it",
             SourceLocation{1, 8},
             11},
            {kStatementNotGenerated}});
}

// The call SQLite stores rather than prepares is the one that reaches codegen from `--db`, so the
// warning has to survive a trigger body — and underline the call where it stands there. The step
// holding the refused call is unmappable, so the whole trigger goes with it.
TEST_CASE("codegen: a wrong arity inside a trigger body is not generated") {
    const auto result =
        generateFull("CREATE TRIGGER tr AFTER INSERT ON users BEGIN SELECT row_number(NEW.id) OVER (); END;");
    REQUIRE(result.code.empty());
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"row_number() takes no argument in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function row_number() — but stores a trigger or a view holding it",
             SourceLocation{1, 54},
             26},
            {"a statement in the trigger body is not mapped to sqlite_orm codegen", SourceLocation{1, 47}, 33},
            {kStatementNotGenerated}});
}

// Every window form the registry holds is pinned by a call written with an argument count SQLite
// refuses, so that widening a row cannot pass unnoticed; the eight the cases above leave out are
// called here. `sqlite3` 3.51.0 refuses each of them with `wrong number of arguments to function`.
TEST_CASE("codegen: every window form is refused on an argument count SQLite refuses") {
    const auto result =
        generateFull("SELECT cume_dist(id) OVER (), first_value(id, 1) OVER (), last_value() OVER (), "
                     "nth_value(id, 1, 2) OVER (), lead(id, 1, 0, 9) OVER (), rank(id) OVER (), dense_rank(id) "
                     "OVER (), percent_rank(id) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"cume_dist() takes no argument in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function cume_dist() — but stores a trigger or a view holding it",
             SourceLocation{1, 8},
             21},
            {"first_value() takes 1 argument in sqlite_orm, and the call is written with 2 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function first_value() — but stores a trigger or a view holding it",
             SourceLocation{1, 31},
             26},
            {"last_value() takes 1 argument in sqlite_orm, and the call is written with 0 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function last_value() — but stores a trigger or a view holding it",
             SourceLocation{1, 59},
             20},
            {"nth_value() takes 2 arguments in sqlite_orm, and the call is written with 3 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function nth_value() — but stores a trigger or a view holding it",
             SourceLocation{1, 81},
             27},
            {"lead() takes 1 to 3 arguments in sqlite_orm, and the call is written with 4 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function lead() — but stores a trigger or a view holding it",
             SourceLocation{1, 110},
             25},
            {"rank() takes no argument in sqlite_orm, and the call is written with 1 argument: the library declares no "
             "overload for that many, so there is no form to generate the call as. SQLite refuses the same call — "
             "wrong number of arguments to function rank() — but stores a trigger or a view holding it",
             SourceLocation{1, 137},
             16},
            {"dense_rank() takes no argument in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function dense_rank() — but stores a trigger or a view holding it",
             SourceLocation{1, 155},
             22},
            {"percent_rank() takes no argument in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function percent_rank() — but stores a trigger or a view holding it",
             SourceLocation{1, 179},
             24},
            {kStatementNotGenerated}});
}

// A row is two bounds, and moving either one is a wrong answer of its own, so the end every case
// above leaves unwritten is written here: a count over the maximum for `ntile`, `last_value` and
// `match`, one under the minimum for `lead`, `first_value` and `nth_value`. The ranking functions
// take no argument at all, so a count under their minimum cannot be written. `sqlite3` 3.51.0
// refuses each of these six calls as well.
TEST_CASE("codegen: the other bound of every window form is refused too") {
    const auto result =
        generateFull("SELECT ntile(id, 2) OVER (), lead() OVER (), first_value() OVER (), last_value(id, 1) OVER "
                     "(), nth_value(id) OVER (), match(name, 'x', 'y') FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"ntile() takes 1 argument in sqlite_orm, and the call is written with 2 arguments: the library declares "
             "no overload for that many, so there is no form to generate the call as. SQLite refuses the same call — "
             "wrong number of arguments to function ntile() — but stores a trigger or a view holding it",
             SourceLocation{1, 8},
             20},
            {"lead() takes 1 to 3 arguments in sqlite_orm, and the call is written with 0 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function lead() — but stores a trigger or a view holding it",
             SourceLocation{1, 30},
             14},
            {"first_value() takes 1 argument in sqlite_orm, and the call is written with 0 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function first_value() — but stores a trigger or a view holding it",
             SourceLocation{1, 46},
             21},
            {"last_value() takes 1 argument in sqlite_orm, and the call is written with 2 arguments: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function last_value() — but stores a trigger or a view holding it",
             SourceLocation{1, 69},
             25},
            {"nth_value() takes 2 arguments in sqlite_orm, and the call is written with 1 argument: the library "
             "declares no overload for that many, so there is no form to generate the call as. SQLite refuses the same "
             "call — wrong number of arguments to function nth_value() — but stores a trigger or a view holding it",
             SourceLocation{1, 96},
             21},
            {"match() takes 2 arguments in sqlite_orm, and the call is written with 3 arguments: the library declares "
             "no overload for that many, so there is no form to generate the call as. SQLite refuses the same call — "
             "wrong number of arguments to function match() — but stores a trigger or a view holding it",
             SourceLocation{1, 119},
             21},
            {kStatementNotGenerated}});
}

// Every argument count SQLite accepts is one sqlite_orm has an overload for, so none of these
// warns; the counts are the ones `sqlite3` 3.51.0 prepares.
TEST_CASE("codegen: the argument counts SQLite accepts generate without a warning") {
    const auto lagAndLead =
        generateFull("SELECT lag(id) OVER (), lag(id, 1) OVER (), lag(id, 1, 0) OVER (), lead(id) OVER (), "
                     "lead(id, 1) OVER (), lead(id, 1, 0) OVER () FROM users;");
    REQUIRE(lagAndLead.code ==
            "auto rows = storage.select(columns(lag(&Users::id).over(), lag(&Users::id, 1).over(), lag(&Users::id, 1, "
            "0).over(), lead(&Users::id).over(), lead(&Users::id, 1).over(), lead(&Users::id, 1, 0).over()));");
    REQUIRE(lagAndLead.warnings == std::vector<CodegenWarning>{});

    const auto others = generateFull("SELECT row_number() OVER (), rank() OVER (), dense_rank() OVER (), "
                                     "percent_rank() OVER (), cume_dist() OVER (), ntile(2) OVER (), "
                                     "first_value(id) OVER (), last_value(id) OVER (), nth_value(id, 1) OVER () "
                                     "FROM users;");
    REQUIRE(others.code ==
            "auto rows = storage.select(columns(row_number().over(), rank().over(), dense_rank().over(), "
            "percent_rank().over(), cume_dist().over(), ntile(2).over(), first_value(&Users::id).over(), "
            "last_value(&Users::id).over(), nth_value(&Users::id, 1).over()));");
    REQUIRE(others.warnings == std::vector<CodegenWarning>{});
}

// The registry covers the built-ins as well as the window forms, which is what card
// 1868323633923884702 asked for: a variadic name generates as written — the scalar
// `max(X, Y, ...)` takes the three arguments SQLite accepts here, on the C++20 and on the legacy
// header path alike — while `abs(a, 1)`, which SQLite refuses too, is refused rather than
// generated silently into code that compiles on neither path. An unknown name becomes a
// user-defined function instead, whatever it is written with, and the gate lets it through.
TEST_CASE("codegen: a variadic form generates as written and a wrong built-in arity does not") {
    const auto variadic = generateFull("SELECT max(id, id, id) FROM users;");
    REQUIRE(variadic.code == "auto rows = storage.select(max(&Users::id, &Users::id, &Users::id));");
    REQUIRE(variadic.warnings == std::vector<CodegenWarning>{});

    const auto wrongArityBuiltin = generateFull("SELECT abs(id, 1) FROM users;");
    REQUIRE(wrongArityBuiltin.code.empty());
    REQUIRE(wrongArityBuiltin.warnings ==
            std::vector<CodegenWarning>{
                {"abs() takes 1 argument in sqlite_orm, and the call is written with 2 arguments: the library declares "
                 "no overload for that many, so there is no form to generate the call as. SQLite refuses the same call "
                 "— wrong number of arguments to function abs() — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 10},
                {kStatementNotGenerated}});
}

// The same `filter()` sqlite_orm withholds from the window functions is missing from every other
// form that is not an aggregate function call: a scalar function, a MATCH in its function
// spelling, the argument-less `count()` and the `func<…>()` a user-defined function is written as
// all carry none, so the gate refuses each of them. SQLite refuses a FILTER on a built-in
// non-aggregate too — with the diagnostic each warning quotes, checked against sqlite3 3.51.0 —
// but stores a trigger or a view holding one, which is how such a call reaches codegen.
TEST_CASE("codegen: a FILTER over a scalar function is not generated") {
    const auto result = generateFull("SELECT upper(name) FILTER (WHERE id > 0) FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"upper() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a FILTER, "
                 "so there is no form to generate the call as. SQLite refuses the same call — FILTER may not be used "
                 "with non-aggregate upper() — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 33},
                {kStatementNotGenerated}});
}

TEST_CASE("codegen: a FILTER over a scalar function under an OVER quotes the window diagnostic") {
    const auto result = generateFull("SELECT upper(name) FILTER (WHERE id > 0) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"upper() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a FILTER, "
                 "so there is no form to generate the call as. SQLite refuses the same call — upper() may not be used "
                 "as a window function — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 41},
                {kStatementNotGenerated}});
}

TEST_CASE("codegen: a FILTER over a window function without an OVER is not generated") {
    const auto result = generateFull("SELECT row_number() FILTER (WHERE id > 0) FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"row_number() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a "
                 "FILTER, so there is no form to generate the call as. SQLite refuses the same call — misuse of window "
                 "function row_number() — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 34},
                {kStatementNotGenerated}});
}

TEST_CASE("codegen: a FILTER over a function-spelled MATCH is not generated") {
    const auto result = generateFull("SELECT match(name, 'x') FILTER (WHERE id > 0) FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"match() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a FILTER, "
                 "so there is no form to generate the call as. SQLite refuses the same call — FILTER may not be used "
                 "with non-aggregate match() — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 38},
                {kStatementNotGenerated}});
}

// MAX and MIN are the aggregates in their one-argument form alone: sqlite_orm picks the scalar
// overload from a second argument on, and SQLite makes the same split.
TEST_CASE("codegen: a FILTER over MAX is refused for its scalar form only") {
    SECTION("aggregate form") {
        const auto result = generateFull("SELECT max(id) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(max(&Users::id).filter(where(c(&Users::id) > 0)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("scalar form") {
        const auto result = generateFull("SELECT max(id, size) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"max() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a "
                     "FILTER, so there is no form to generate the call as. SQLite refuses the same call — FILTER may "
                     "not be used with non-aggregate max() — but stores a trigger or a view holding it",
                     SourceLocation{1, 8},
                     35},
                    {kStatementNotGenerated}});
    }
}

// `count(*)` is generated as `count_asterisk_t`, which takes a FILTER; the argument-less `count()`
// SQLite counts the same rows with comes out a `count_asterisk_without_type`, which holds nothing
// at all. The SQL is well formed either way, so the warning says so.
TEST_CASE("codegen: a FILTER over the argument-less count() is refused, over count(*) it is not") {
    SECTION("count(*)") {
        const auto result = generateFull("SELECT count(*) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(count<Users>().filter(where(c(&Users::id) > 0)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("count()") {
        const auto result = generateFull("SELECT count() FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"count() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a "
                     "FILTER, so there is no form to generate the call as. SQLite takes the same call — count() counts "
                     "the rows count(*) does — so the SQL is well formed and the generated code alone is not",
                     SourceLocation{1, 8},
                     29},
                    {kStatementNotGenerated}});
    }
}

// A user-defined function is written as a `func<…>()` call, which sqlite_orm gives no `filter()`
// whatever the function is registered as — so unlike the built-in non-aggregates, the SQL itself
// may be perfectly well formed.
TEST_CASE("codegen: a FILTER over a user-defined function is not generated") {
    const auto result = generateFull("SELECT myagg(id) FILTER (WHERE id > 0) FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"myagg() has no filter() in sqlite_orm: only the aggregate function calls and count(*) take a FILTER, "
                 "so there is no form to generate the call as. SQLite takes a FILTER over a user-defined aggregate "
                 "function, so the SQL may well be fine while the func<Myagg>() call standing for myagg() is not",
                 SourceLocation{1, 8},
                 31},
                {kStatementNotGenerated}});
}

// Every built-in aggregate sqlite_orm declares as a `builtin_aggregate_function_t` carries a
// `filter()`, so these generate with nothing to warn about.
TEST_CASE("codegen: a FILTER over a built-in aggregate call warns of nothing") {
    SECTION("sum") {
        const auto result = generateFull("SELECT sum(id) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(sum(&Users::id).filter(where(c(&Users::id) > 0)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("avg") {
        const auto result = generateFull("SELECT avg(id) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code ==
                "auto rows = storage.select(as_optional(avg(&Users::id).filter(where(c(&Users::id) > 0))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("total") {
        const auto result = generateFull("SELECT total(id) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(total(&Users::id).filter(where(c(&Users::id) > 0)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("group_concat") {
        const auto result = generateFull("SELECT group_concat(name) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(
            result.code ==
            "auto rows = storage.select(as_optional(group_concat(&Users::name).filter(where(c(&Users::id) > 0))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("json_group_array") {
        const auto result = generateFull("SELECT json_group_array(name) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code ==
                "auto rows = storage.select(json_group_array(&Users::name).filter(where(c(&Users::id) > 0)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("count over DISTINCT") {
        const auto result = generateFull("SELECT count(DISTINCT id) FILTER (WHERE id > 0) FROM users;");
        REQUIRE(result.code ==
                "auto rows = storage.select(count(distinct(&Users::id)).filter(where(c(&Users::id) > 0)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }
}

// The `over()` sqlite_orm declares is the other half of the same gate, and it was the half nobody
// asked about: a FILTER over a form without a `filter()` was refused while an OVER over a form
// without an `over()` was written out all the same, so `abs(id) OVER ()` came out as
// `abs(&Users::id).over()` — code no compiler takes — with nothing warned. sqlite_orm gives
// `over()` to the window functions, to `count(*)` and to the aggregate function calls (and to the
// `filtered_aggregate_function` a FILTER over one returns), so a scalar function, a MATCH in its
// function spelling, the argument-less `count()` and the `func<…>()` a user-defined function is
// written as all carry none. SQLite refuses a windowed non-aggregate too — `upper() may not be
// used as a window function`, checked against sqlite3 3.51.0 — but stores a trigger or a view
// holding one, which is how such a call reaches codegen.
TEST_CASE("codegen: an OVER over a scalar function is not generated") {
    const auto result = generateFull("SELECT upper(name) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"upper() has no over() in sqlite_orm: only the window functions, the aggregate function calls and "
                 "count(*) take an OVER, so there is no form to generate the call as. SQLite refuses the same call — "
                 "upper() may not be used as a window function — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 19},
                {kStatementNotGenerated}});
}

// An OVER naming a window of the WINDOW clause is the same refusal over a shorter span: what the
// warning underlines is the call as written, and SQLite answers a named window the same way.
TEST_CASE("codegen: an OVER naming a window is refused for a form without one") {
    const auto result = generateFull("SELECT upper(name) OVER w FROM users WINDOW w AS (ORDER BY id);");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"upper() has no over() in sqlite_orm: only the window functions, the aggregate function calls and "
                 "count(*) take an OVER, so there is no form to generate the call as. SQLite refuses the same call — "
                 "upper() may not be used as a window function — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 18},
                {kStatementNotGenerated}});
}

TEST_CASE("codegen: an OVER over a function-spelled MATCH is not generated") {
    const auto result = generateFull("SELECT match(name, 'x') OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"match() has no over() in sqlite_orm: only the window functions, the aggregate function calls and "
                 "count(*) take an OVER, so there is no form to generate the call as. SQLite refuses the same call — "
                 "match() may not be used as a window function — but stores a trigger or a view holding it",
                 SourceLocation{1, 8},
                 24},
                {kStatementNotGenerated}});
}

// The same one-argument split the FILTER refusal makes: MAX is the aggregate, which windows, up to
// a second argument, and the scalar overload from there on, which does not.
TEST_CASE("codegen: an OVER over MAX is refused for its scalar form only") {
    SECTION("aggregate form") {
        const auto result = generateFull("SELECT max(id) OVER (ORDER BY id) FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(max(&Users::id).over(order_by(&Users::id)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("scalar form") {
        const auto result = generateFull("SELECT max(id, size) OVER () FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"max() has no over() in sqlite_orm: only the window functions, the aggregate function calls and "
                     "count(*) take an OVER, so there is no form to generate the call as. SQLite refuses the same "
                     "call — max() may not be used as a window function — but stores a trigger or a view holding it",
                     SourceLocation{1, 8},
                     21},
                    {kStatementNotGenerated}});
    }
}

// `count(*)` comes out a `count_asterisk_t`, which windows; the argument-less `count()` SQLite
// counts the same rows with comes out a `count_asterisk_without_type`, which holds nothing at all.
// SQLite windows either, so the warning says the generated code alone is at fault.
TEST_CASE("codegen: an OVER over the argument-less count() is refused, over count(*) it is not") {
    SECTION("count(*)") {
        const auto result = generateFull("SELECT count(*) OVER () FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(count<Users>().over());");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("count()") {
        const auto result = generateFull("SELECT count() OVER () FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"count() has no over() in sqlite_orm: only the window functions, the aggregate function calls and "
                     "count(*) take an OVER, so there is no form to generate the call as. SQLite takes the same call — "
                     "count() counts the rows count(*) does — so the SQL is well formed and the generated code alone "
                     "is not",
                     SourceLocation{1, 8},
                     15},
                    {kStatementNotGenerated}});
    }
}

// A user-defined function is written as a `func<…>()` call, which sqlite_orm gives no `over()`
// whatever the function is registered as — while SQLite windows one registered through
// `sqlite3_create_window_function` (and refuses a plain aggregate or scalar, checked by
// registering all three against sqlite3 3.51.0), so the SQL itself may be perfectly well formed.
TEST_CASE("codegen: an OVER over a user-defined function is not generated") {
    const auto result = generateFull("SELECT myagg(id) OVER () FROM users;");
    REQUIRE(result.code.empty());
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"myagg() has no over() in sqlite_orm: only the window functions, the aggregate function calls and "
                 "count(*) take an OVER, so there is no form to generate the call as. SQLite takes an OVER over a "
                 "user-defined window function, so the SQL may well be fine while the func<Myagg>() call standing for "
                 "myagg() is not",
                 SourceLocation{1, 8},
                 17},
                {kStatementNotGenerated}});
}

// And the forms that do carry an `over()` go on generating with nothing to warn about — the
// aggregate with a FILTER under it included, because `filter()` returns a
// `filtered_aggregate_function`, which declares one of its own.
TEST_CASE("codegen: an OVER over a form that carries one warns of nothing") {
    SECTION("built-in aggregate") {
        const auto result = generateFull("SELECT sum(id) OVER (PARTITION BY name) FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(sum(&Users::id).over(partition_by(&Users::name)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("aggregate under a FILTER") {
        const auto result = generateFull("SELECT sum(id) FILTER (WHERE id > 0) OVER () FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(sum(&Users::id).filter(where(c(&Users::id) > 0)).over());");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }

    SECTION("window function taking an argument") {
        const auto result = generateFull("SELECT lag(id) OVER () FROM users;");
        REQUIRE(result.code == "auto rows = storage.select(lag(&Users::id).over());");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
    }
}

// A DISTINCT under an OVER is the one windowed call sqlite_orm writes and SQLite takes nowhere:
// `count(distinct(&Users::id)).over()` compiles and the storage throws `SQL logic error` when it
// prepares it, because sqlite3 3.51.0 answers `DISTINCT is not supported for window functions`
// over every function — an aggregate, a scalar, a window function, one it does not know — and
// refuses to create a trigger or a view holding the call too. That verdict is the one quoted,
// asked before whatever the registry says of the form.
TEST_CASE("codegen: a DISTINCT under an OVER is not generated") {
    SECTION("count") {
        const auto result = generateFull("SELECT count(DISTINCT id) OVER () FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"count() is written with DISTINCT under an OVER, which SQLite takes over no function — "
                     "DISTINCT is not supported for window functions — so there is no call to generate: code written "
                     "for it would fail when the storage prepares the statement. SQLite refuses the call as it parses "
                     "the SQL, so no trigger or view holding it is ever stored either",
                     SourceLocation{1, 8},
                     26},
                    {kStatementNotGenerated}});
    }

    SECTION("aggregate under a FILTER over a named window") {
        const auto result =
            generateFull("SELECT sum(DISTINCT id) FILTER (WHERE id > 0) OVER w FROM users WINDOW w AS (ORDER BY id);");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"sum() is written with DISTINCT under an OVER, which SQLite takes over no function — "
                     "DISTINCT is not supported for window functions — so there is no call to generate: code written "
                     "for it would fail when the storage prepares the statement. SQLite refuses the call as it parses "
                     "the SQL, so no trigger or view holding it is ever stored either",
                     SourceLocation{1, 8},
                     45},
                    {kStatementNotGenerated}});
    }

    SECTION("scalar function") {
        const auto result = generateFull("SELECT upper(DISTINCT name) OVER () FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"upper() is written with DISTINCT under an OVER, which SQLite takes over no function — "
                     "DISTINCT is not supported for window functions — so there is no call to generate: code written "
                     "for it would fail when the storage prepares the statement. SQLite refuses the call as it parses "
                     "the SQL, so no trigger or view holding it is ever stored either",
                     SourceLocation{1, 8},
                     28},
                    {kStatementNotGenerated}});
    }

    SECTION("window function") {
        const auto result = generateFull("SELECT row_number(DISTINCT id) OVER () FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"row_number() is written with DISTINCT under an OVER, which SQLite takes over no function — "
                     "DISTINCT is not supported for window functions — so there is no call to generate: code written "
                     "for it would fail when the storage prepares the statement. SQLite refuses the call as it parses "
                     "the SQL, so no trigger or view holding it is ever stored either",
                     SourceLocation{1, 8},
                     31},
                    {kStatementNotGenerated}});
    }

    SECTION("user-defined function") {
        const auto result = generateFull("SELECT myagg(DISTINCT id) OVER () FROM users;");
        REQUIRE(result.code.empty());
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{
                    {"myagg() is written with DISTINCT under an OVER, which SQLite takes over no function — "
                     "DISTINCT is not supported for window functions — so there is no call to generate: code written "
                     "for it would fail when the storage prepares the statement. SQLite refuses the call as it parses "
                     "the SQL, so no trigger or view holding it is ever stored either",
                     SourceLocation{1, 8},
                     26},
                    {kStatementNotGenerated}});
    }
}

TEST_CASE("codegen: WINDOW clause maps to window(...) on select") {
    REQUIRE(generate("SELECT row_number() OVER w FROM users WINDOW w AS (ORDER BY id);") ==
            "auto rows = storage.select(row_number().over(window_ref(\"w\")), "
            "window(\"w\", order_by(&Users::id)));");
}

TEST_CASE("codegen: WITH RECURSIVE VALUES(1) UNION ALL — Klaus example") {
    constexpr std::string_view sql =
        "WITH RECURSIVE cnt(x) AS(VALUES(1) UNION ALL SELECT x + 1 FROM cnt WHERE x < 1000000) SELECT x FROM cnt;";

    SECTION("default indexed_typedef style") {
        REQUIRE(generate(sql) ==
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto cnt__x = colalias_a{};\n"
                "auto rows = storage.with_recursive(cte<cte_0>(\"x\").as(union_all(select(1 >>= cnt__x), "
                "select(column<cte_0>(cnt__x) + 1, where(column<cte_0>(cnt__x) < 1000000)))), "
                "select(column<cte_0>(cnt__x)));");
    }

    SECTION("cpp20_monikers style") {
        CodeGenPolicy codeGenPolicy;
        codeGenPolicy.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
        auto result = generateWithPolicy(sql, codeGenPolicy);
        REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                               "constexpr orm_cte_moniker auto cnt_cte = \"cnt\"_cte;\n"
                               "constexpr orm_column_alias auto cnt__x = \"x\"_col;\n"
                               "auto rows = storage.with_recursive(cnt_cte(cnt__x).as(union_all(select(1), "
                               "select(cnt_cte->*cnt__x + 1, where(cnt_cte->*cnt__x < 1000000)))), "
                               "select(cnt_cte->*cnt__x));");
    }
}

TEST_CASE("codegen: targetCppStandard 17 drops the C++20 with_cte_style option") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 17;
    auto result = generateWithPolicy("WITH cnt(x) AS (SELECT 1 AS x) SELECT x FROM cnt;", policy);
    const DecisionPoint* dp = nullptr;
    for (const auto& candidate: result.decisionPoints) {
        if (candidate.category == "with_cte_style") {
            dp = &candidate;
        }
    }
    REQUIRE(dp != nullptr);
    for (const auto& option: dp->options) {
        CHECK(option.value != "cpp20_monikers");
        CHECK(option.minCppStandard <= 17);
    }
    CHECK(dp->chosenValue != "cpp20_monikers");
}

TEST_CASE("codegen: explicit cpp20_monikers policy overridden by targetCppStandard 17") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 17;
    policy.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    auto result = generateWithPolicy("WITH cnt(x) AS (SELECT 1 AS x) SELECT x FROM cnt;", policy);
    for (const auto& candidate: result.decisionPoints) {
        if (candidate.category == "with_cte_style") {
            CHECK(candidate.chosenValue != "cpp20_monikers");
        }
    }
    CHECK(result.code.find("orm_cte_moniker") == std::string::npos);
}

TEST_CASE("codegen: WITH … SELECT * FROM cte wraps the outer select (regression)") {
    // Previously the outer `SELECT *` rendered as storage.get_all<cte_0>(), which is not a
    // storage.with() argument, so the whole WITH was dropped and the code referenced an
    // undefined cte_0. It must now wrap as storage.with(…, select(asterisk<cte_0>())).
    REQUIRE(generate("WITH e(id, name, salary) AS (SELECT id, name, salary FROM employee WHERE salary > 60000.0) "
                     "SELECT * FROM e;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto e__id = colalias_a{};\n"
            "constexpr auto e__name = colalias_b{};\n"
            "constexpr auto e__salary = colalias_c{};\n"
            "auto rows = storage.with(cte<cte_0>(\"id\", \"name\", \"salary\").as(select(columns("
            "&Employee::id >>= e__id, &Employee::name >>= e__name, &Employee::salary >>= e__salary), "
            "where(c(&Employee::salary) > 60000.0))), select(asterisk<cte_0>()));");
}

TEST_CASE("codegen: WITH … SELECT * FROM cte cpp20_monikers also wraps") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    CodeGenResult result =
        generateWithPolicy("WITH e(id, name, salary) AS (SELECT id, name, salary FROM employee WHERE salary > 60000.0) "
                           "SELECT * FROM e;",
                           pol);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "constexpr orm_cte_moniker auto e_cte = \"e\"_cte;\n"
                           "constexpr orm_column_alias auto e__id = \"id\"_col;\n"
                           "constexpr orm_column_alias auto e__name = \"name\"_col;\n"
                           "constexpr orm_column_alias auto e__salary = \"salary\"_col;\n"
                           "auto rows = storage.with(e_cte(e__id, e__name, e__salary).as(select(columns("
                           "&Employee::id, &Employee::name, &Employee::salary), "
                           "where(c(&Employee::salary) > 60000.0))), select(asterisk<e_cte>()));");
}

// A subquery inside a statement whose FROM is a CTE reads its own FROM, and that is the table its
// columns belong to. The implicit-CTE marks the enclosing select left on the context were taken out
// of it with `std::move`, which leaves an `std::optional` engaged over an emptied string, so the
// subquery read that leftover as an implicit CTE source of its own and spelled `u`'s column
// `column<>("b")` — a form sqlite_orm declares no overload for, handed out at exit 0. The
// `from<cte_0>()` beside it is what keeps the table the subquery names out of the FROM sqlite_orm
// infers for this level, the way an ordinary select's is spelled out for the same reason.
TEST_CASE("codegen: a subquery under a CTE-sourced select names its own table") {
    const std::string prologue = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n";

    REQUIRE(generate("WITH c AS (SELECT a FROM t) SELECT a FROM c WHERE (SELECT b FROM u);") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&T::a)), select(column<cte_0>(&T::a), "
                       "from<cte_0>(), where(select(&U::b))));");
    REQUIRE(generate("WITH c AS (SELECT a FROM t) SELECT a FROM c WHERE a > (SELECT b FROM u);") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&T::a)), select(column<cte_0>(&T::a), "
                       "from<cte_0>(), where(column<cte_0>(&T::a) > select(&U::b))));");
    REQUIRE(generate("WITH c AS (SELECT a FROM t) SELECT a FROM c WHERE a IN (SELECT b FROM u);") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&T::a)), select(column<cte_0>(&T::a), "
                       "from<cte_0>(), where(in(column<cte_0>(&T::a), select(&U::b)))));");
    REQUIRE(generate("WITH c AS (SELECT a FROM t) SELECT a FROM c WHERE EXISTS (SELECT b FROM u);") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&T::a)), select(column<cte_0>(&T::a), "
                       "from<cte_0>(), where(exists(select(&U::b)))));");
}

TEST_CASE("codegen: WITH cpp20_monikers declares the table alias of the outer SELECT") {
    constexpr std::string_view sql =
        "WITH c AS (SELECT id FROM users) SELECT u.name FROM users u WHERE u.id IN (SELECT id FROM c);";
    const std::string expected = "using namespace sqlite_orm::literals;\n"
                                 "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                                 "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                                 "auto rows = storage.with(c_cte().as(select(&Users::id)), select(u->*&Users::name, "
                                 "from<u>(), where(in(u->*&Users::id, select(c_cte->*&Users::id)))));";
    SECTION("chosen style") {
        CodeGenPolicy pol;
        pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
        REQUIRE(generateWithPolicy(sql, pol).code == expected);
    }
    SECTION("option of the with_cte_style decision point") {
        const CodeGenResult result = generateFull(sql);
        std::vector<std::string> cpp20MonikerCodes;
        for (const auto& dp: result.decisionPoints) {
            if (dp.category == "with_cte_style") {
                for (const auto& option: dp.options) {
                    if (option.value == "cpp20_monikers") {
                        cpp20MonikerCodes.push_back(option.code);
                    }
                }
            }
        }
        REQUIRE(cpp20MonikerCodes == std::vector<std::string>{expected});
    }
}

TEST_CASE("codegen: WITH cpp20_monikers declares an alias shared by the CTE body and the outer SELECT once") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    CodeGenResult codeGenResult = generateWithPolicy(
        "WITH c AS (SELECT u.id FROM users u) SELECT u.name FROM users u WHERE u.id IN (SELECT id FROM c);",
        pol);
    REQUIRE(codeGenResult.code == "using namespace sqlite_orm::literals;\n"
                                  "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                                  "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                                  "auto rows = storage.with(c_cte(&Users::id).as(select(u->*&Users::id)), "
                                  "select(u->*&Users::name, from<u>(), "
                                  "where(in(u->*&Users::id, select(c_cte->*&Users::id)))));");
}

// sqlite_orm reads a column of a table alias in the driving SELECT of a CTE as an unnamed
// expression and gives the CTE column a numeric alias, so `column<cte_0>(&Users::id)` compiled and
// threw "Column not found" when the statement was prepared (card 495). The CTE names the member
// itself, `std::ignore` keeping the name and the reference sqlite_orm gives any other column.
TEST_CASE("codegen: WITH names the member of a CTE column read through a table alias") {
    const std::string prologue = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(generate("WITH c AS (SELECT u.id FROM users u) SELECT u.name FROM users u WHERE u.id IN (SELECT id FROM "
                     "c);") ==
            prologue + "auto rows = storage.with(cte<cte_0>(&Users::id).as(select(alias_column<alias_a<Users>>(&Users::"
                       "id))), select(alias_column<alias_a<Users>>(&Users::name), from<alias_a<Users>>(), "
                       "where(in(alias_column<alias_a<Users>>(&Users::id), select(column<cte_0>(&Users::id))))));");
    REQUIRE(generate("WITH c AS (SELECT id FROM users u) SELECT id FROM c;") ==
            prologue + "auto rows = storage.with(cte<cte_0>(&Users::id).as(select(alias_column<alias_a<Users>>(&Users::"
                       "id))), select(column<cte_0>(&Users::id)));");
    REQUIRE(generate("WITH c AS (SELECT u.id, u.id + 1, u.name FROM users u) SELECT id, name FROM c;") ==
            prologue + "auto rows = storage.with(cte<cte_0>(&Users::id, std::ignore, &Users::name).as(select(columns("
                       "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::id) + 1, "
                       "alias_column<alias_a<Users>>(&Users::name)))), select(columns(column<cte_0>(&Users::id), "
                       "column<cte_0>(&Users::name))));");
    // sqlite_orm takes the columns of a compound CTE from its first arm alone.
    REQUIRE(generate("WITH c AS (SELECT u.id FROM users u UNION SELECT 5) SELECT id FROM c;") ==
            prologue + "auto rows = storage.with(cte<cte_0>(&Users::id).as(union_(select(alias_column<alias_a<Users>>(&"
                       "Users::id)), select(5))), select(column<cte_0>(&Users::id)));");
    REQUIRE(generate("WITH c AS (SELECT 5 UNION SELECT u.id FROM users u) SELECT * FROM c;") ==
            prologue +
                "auto rows = storage.with(cte<cte_0>().as(union_(select(5), select(alias_column<alias_a<Users>>(&"
                "Users::id)))), select(asterisk<cte_0>()));");
    // A column list names the columns already, and a bare column is a member pointer sqlite_orm finds.
    REQUIRE(generate("WITH c(k) AS (SELECT u.id FROM users u) SELECT k FROM c;") ==
            prologue + "constexpr auto c__k = colalias_a{};\n"
                       "auto rows = storage.with(cte<cte_0>(\"k\").as(select(alias_column<alias_a<Users>>(&Users::id) "
                       ">>= c__k)), select(column<cte_0>(c__k)));");
    REQUIRE(generate("WITH c AS (SELECT id FROM users) SELECT id FROM c;") ==
            prologue +
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), select(column<cte_0>(&Users::id)));");
}

// An `AS` name of a CTE column declares no member: sqlite_orm refers to the column of
// `WITH c AS (SELECT id AS cid FROM users)` through the member its driving SELECT reads,
// `column<cte_0>(&Users::id)`. The code generated before named `&Users::cid`, which `Users` does not
// declare, and did not compile (card 474).
TEST_CASE("codegen: WITH refers to a CTE column named by AS through the member it reads") {
    const std::string prologue = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(generate("WITH c AS (SELECT id AS cid FROM users) SELECT name FROM c INNER JOIN users ON users.id = "
                     "c.cid;") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), select(&Users::name, "
                       "inner_join<Users>(on(c(&Users::id) == column<cte_0>(&Users::id)))));");
    REQUIRE(generate("WITH c AS (SELECT id AS cid FROM users) SELECT cid FROM c WHERE cid > 1;") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                       "select(column<cte_0>(&Users::id), where(column<cte_0>(&Users::id) > 1)));");
    REQUIRE(generate("WITH c AS (SELECT users.name AS nm FROM users) SELECT c.nm FROM c;") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::name)), "
                       "select(column<cte_0>(&Users::name)));");
    // An alias may spell another member of the same struct; the column is still the one read.
    REQUIRE(generate("WITH c AS (SELECT id AS name, name AS id FROM users) SELECT name FROM c WHERE id > 'a';") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
                       "select(column<cte_0>(&Users::id), where(column<cte_0>(&Users::name) > \"a\")));");
    // A column of a table alias is named by the CTE itself, and the outer reference reads that member.
    REQUIRE(generate("WITH c AS (SELECT u.name AS nm FROM users u) SELECT c.nm FROM c;") ==
            prologue + "auto rows = storage.with(cte<cte_0>(&Users::name).as(select(alias_column<alias_a<Users>>(&"
                       "Users::name))), select(column<cte_0>(&Users::name)));");
    // The recursive arm reads the CTE the driving SELECT has named already.
    REQUIRE(generate("WITH RECURSIVE c AS (SELECT id AS n FROM users UNION ALL SELECT n + 1 FROM c WHERE n < 3) "
                     "SELECT n FROM c;") ==
            prologue + "auto rows = storage.with_recursive(cte<cte_0>().as(union_all(select(&Users::id), "
                       "select(column<cte_0>(&Users::id) + 1, where(column<cte_0>(&Users::id) < 3)))), "
                       "select(column<cte_0>(&Users::id)));");
}

TEST_CASE("codegen: WITH cpp20_monikers refers to a CTE column named by AS through the member it reads") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    const CodeGenResult result =
        generateWithPolicySuppressWithCteDp("WITH c AS (SELECT id AS cid FROM users) SELECT c.cid FROM c;", pol);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                           "auto rows = storage.with(c_cte().as(select(&Users::id)), select(c_cte->*&Users::id));");
}

// An expression a CTE names by `AS` is read through no member at all, so sqlite_orm can refer to it
// only by an alias the CTE declares: the CTE is generated with the column list its driving SELECT
// gives it, as `WITH c(k) AS (...)` is. Before, the outer reference named `&Users::k`, which
// `Users` does not declare, and did not compile (card 474). An expression with no alias beside it
// takes the name SQLite gives it, its text as written.
TEST_CASE("codegen: WITH declares the column list of a CTE that names an expression by AS") {
    const std::string prologue = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(generate("WITH c AS (SELECT id + 0 AS k FROM users) SELECT k FROM c;") ==
            prologue + "constexpr auto c__k = colalias_a{};\n"
                       "auto rows = storage.with(cte<cte_0>(\"k\").as(select(c(&Users::id) + 0 >>= c__k)), "
                       "select(column<cte_0>(c__k)));");
    REQUIRE(generate("WITH c AS (SELECT upper(name) AS nm, id AS k FROM users) SELECT nm, k FROM c;") ==
            prologue + "constexpr auto c__nm = colalias_a{};\n"
                       "constexpr auto c__k = colalias_b{};\n"
                       "auto rows = storage.with(cte<cte_0>(\"nm\", \"k\").as(select(columns(upper(&Users::name) "
                       ">>= c__nm, &Users::id >>= c__k))), select(columns(column<cte_0>(c__nm), "
                       "column<cte_0>(c__k))));");
    REQUIRE(generate("WITH c AS (SELECT upper(name) AS nm, lower( name ) FROM users) SELECT c.nm FROM c;") ==
            prologue + "constexpr auto c__nm = colalias_a{};\n"
                       "constexpr auto c__lower__name__ = colalias_b{};\n"
                       "auto rows = storage.with(cte<cte_0>(\"nm\", \"lower( name )\").as(select(columns("
                       "upper(&Users::name) >>= c__nm, lower(&Users::name) >>= c__lower__name__))), "
                       "select(column<cte_0>(c__nm)));");
    // A recursive CTE takes the names of its first SELECT, which its recursive arm then reads.
    REQUIRE(
        generate("WITH RECURSIVE c AS (SELECT 1 AS n UNION ALL SELECT n + 1 FROM c WHERE n < 5) SELECT n FROM c;") ==
        prologue + "constexpr auto c__n = colalias_a{};\n"
                   "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(1 >>= c__n), "
                   "select(column<cte_0>(c__n) + 1, where(column<cte_0>(c__n) < 5)))), "
                   "select(column<cte_0>(c__n)));");
    // A CTE naming columns by AS alone keeps referring to them through the members they read.
    REQUIRE(generate("WITH c AS (SELECT id AS cid FROM users) SELECT cid FROM c WHERE cid > 1;") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                       "select(column<cte_0>(&Users::id), where(column<cte_0>(&Users::id) > 1)));");
}

// A column qualified with the alias a FROM reads a CTE under is that CTE's column, written as it is
// with no qualifier, since generated code writes no alias for a CTE source. Before, `x.nm` of `FROM c AS x` came out
// `&cte_0::nm`, a member the CTE typedef does not have, and did not compile (card 615). A FROM alias
// shadows a CTE of the same name, as SQLite resolves it.
TEST_CASE("codegen: WITH resolves a column qualified with the alias of a CTE source to that CTE") {
    const std::string prologue = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(generate("WITH c AS (SELECT upper(name) AS nm FROM users) SELECT x.nm FROM c AS x;") ==
            prologue + "constexpr auto c__nm = colalias_a{};\n"
                       "auto rows = storage.with(cte<cte_0>(\"nm\").as(select(upper(&Users::name) >>= c__nm)), "
                       "select(column<cte_0>(c__nm)));");
    REQUIRE(generate("WITH c AS (SELECT upper(name) AS nm FROM users) SELECT x.nm FROM c x JOIN users u ON u.name = "
                     "x.nm;") ==
            prologue + "constexpr auto c__nm = colalias_a{};\n"
                       "auto rows = storage.with(cte<cte_0>(\"nm\").as(select(upper(&Users::name) >>= c__nm)), "
                       "select(column<cte_0>(c__nm), join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::"
                       "name) == column<cte_0>(c__nm)))));");
    // A subquery reaches the alias of the query around it.
    REQUIRE(generate("WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x WHERE EXISTS (SELECT 1 FROM users "
                     "WHERE users.id = x.id);") ==
            prologue +
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), select(column<cte_0>(&Users::id), "
                "from<cte_0>(), where(exists(select(1, from<Users>(), where(c(&Users::id) == "
                "column<cte_0>(&Users::id)))))));");
    REQUIRE(generate("WITH x AS (SELECT name FROM users) SELECT x.name FROM users AS x;") ==
            prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::name)), "
                       "select(alias_column<alias_a<Users>>(&Users::name)));");
}

// A FROM that reads one CTE under several names reads each aliased source through an alias of its
// own, `alias_a<cte_0>`, which sqlite_orm writes as `"1" "a"`. They all came out as the one plain
// CTE before: `x.id = y.id + 1` compared a row with itself and the query answered no rows where
// SQLite answers some (cards 615, 627). Only sources the SQL leaves unaliased are still the one
// plain CTE, which is reported once for each such CTE, in the outer query and a subquery alike.
TEST_CASE("codegen: WITH reads each source of a FROM reading one CTE under several names through its alias") {
    const std::string prologue = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n";
    const CodegenWarning withWarning{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and "
                                     "`using namespace sqlite_orm::literals` scope for `_ctealias`"};
    {
        const auto result = generateFull("WITH c AS (SELECT upper(name) AS nm FROM users) SELECT x.nm, y.nm FROM c AS "
                                         "x JOIN c AS y ON x.nm = y.nm;");
        REQUIRE(
            result.code ==
            prologue +
                "constexpr auto c__nm = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"nm\").as(select(upper(&Users::name) "
                ">>= c__nm)), select(columns(alias_column<alias_a<cte_0>>(c__nm), "
                "alias_column<alias_b<cte_0>>(c__nm)), from<alias_a<cte_0>>(), join<alias_b<cte_0>>(on(alias_column<"
                "alias_a<cte_0>>(c__nm) == alias_column<alias_b<cte_0>>(c__nm)))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    {
        const auto result =
            generateFull("WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x, c AS y WHERE x.id = y.id + 1;");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(alias_column<alias_a<cte_0>>(&Users::id), where(alias_column<alias_a<"
                                          "cte_0>>(&Users::id) == alias_column<alias_b<cte_0>>(&Users::id) + 1)));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    // A column naming no source is the left source's under USING and NATURAL, as SQLite answers
    // it: the plain CTE is no source of that FROM, and `"1"."id"` failed to prepare.
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT id FROM c x JOIN c y USING (id);");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(alias_column<alias_a<cte_0>>(&Users::id), from<alias_a<cte_0>>(), "
                                          "join<alias_b<cte_0>>(using_(column<cte_0>(&Users::id)))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT id FROM c x NATURAL JOIN c y;");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(alias_column<alias_a<cte_0>>(&Users::id), from<alias_a<cte_0>>(), "
                                          "natural_join<alias_b<cte_0>>()));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    // An unaliased source stays the plain CTE beside the aliased ones.
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT count(*) FROM c, c AS y, c AS z;");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(count<cte_0>(), from<cte_0, alias_a<cte_0>, alias_b<cte_0>>()));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT id FROM users WHERE id IN (SELECT "
                                         "x.id FROM c x, c y WHERE x.id < y.id);");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(&Users::id, from<Users>(), where(in(&Users::id, "
                                          "select(alias_column<alias_a<cte_0>>(&Users::id), where(alias_column<alias_a<"
                                          "cte_0>>(&Users::id) < alias_column<alias_b<cte_0>>(&Users::id)))))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    // A bare `*` over a self-join of a CTE stands for the columns the CTE names, through each
    // alias, so both sides are read: `asterisk<cte_0>()` read the leading one alone (card 726).
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT * FROM c x JOIN c y ON x.id < y.id;");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(columns(alias_column<alias_a<cte_0>>(&Users::id), "
                                          "alias_column<alias_b<cte_0>>(&Users::id)), from<alias_a<cte_0>>(), "
                                          "join<alias_b<cte_0>>(on(alias_column<alias_a<cte_0>>(&Users::id) < "
                                          "alias_column<alias_b<cte_0>>(&Users::id)))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    // A subquery reading the CTE once reads the plain CTE, which an aliased source of the enclosing
    // query is not: the correlated column needs no warning.
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT x.id FROM c x JOIN c y ON x.id < "
                                         "y.id WHERE EXISTS (SELECT 1 FROM c AS z WHERE z.id > y.id);");
        REQUIRE(result.code ==
                prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                           "select(alias_column<alias_a<cte_0>>(&Users::id), from<alias_a<cte_0>>(), "
                           "join<alias_b<cte_0>>(on(alias_column<alias_a<cte_0>>(&Users::id) < alias_column<alias_b<"
                           "cte_0>>(&Users::id))), where(exists(select(1, from<cte_0>(), where(column<cte_0>(&Users::"
                           "id) > alias_column<alias_b<cte_0>>(&Users::id)))))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    // Sources left unaliased have no alias to be read through.
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT count(*) FROM c, c;");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(count<cte_0>()));");
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{{"the FROM reads CTE `c` more than once with no alias; sqlite_orm reads "
                                             "those sources as one and the query answers other rows than SQLite's"},
                                            withWarning});
    }
    // The C++20 alias styles declare an alias of the CTE.
    {
        CodeGenPolicy policy;
        policy.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
        const auto result = generateWithPolicy(
            "WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x, c AS y WHERE x.id = y.id + 1;",
            policy);
        REQUIRE(result.code == prologue + "constexpr orm_table_alias auto x = \"x\"_alias.for_<cte_0>();\n"
                                          "constexpr orm_table_alias auto y = \"y\"_alias.for_<cte_0>();\n"
                                          "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(x->*&Users::id, where(x->*&Users::id == y->*&Users::id + 1)));");
    }
    {
        CodeGenPolicy policy;
        policy.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
        const auto result = generateWithPolicy(
            "WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x, c AS y WHERE x.id = y.id + 1;",
            policy);
        REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                               "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                               "constexpr orm_table_alias auto x = \"x\"_alias.for_<c_cte>();\n"
                               "constexpr orm_table_alias auto y = \"y\"_alias.for_<c_cte>();\n"
                               "auto rows = storage.with(c_cte().as(select(&Users::id)), "
                               "select(x->*&Users::id, where(x->*&Users::id == y->*&Users::id + 1)));");
    }
    // A correlated subquery reading the plain CTE of the enclosing query is such a FROM too: the
    // column of the enclosing query is written as one of the subquery's CTE, which SQL shadows.
    const auto enclosingCte = [](const std::string& column) {
        return column + " is a column of CTE `c` of an enclosing query, and the subquery's FROM reads that CTE as "
                        "well; generated code writes no alias for a CTE source, so sqlite_orm reads them as one and "
                        "the query answers other rows than SQLite's";
    };
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x WHERE EXISTS "
                                         "(SELECT 1 FROM c AS y WHERE y.id > x.id);");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(column<cte_0>(&Users::id), where(exists(select(1, "
                                          "where(column<cte_0>(&Users::id) > column<cte_0>(&Users::id)))))));");
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{{enclosingCte("x.id"), SourceLocation{1, 106}, 4}, withWarning});
    }
    {
        const auto result = generateFull("WITH c AS (SELECT id FROM users) SELECT c.id FROM c WHERE EXISTS "
                                         "(SELECT 1 FROM c AS y WHERE y.id > c.id);");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(column<cte_0>(&Users::id), where(exists(select(1, "
                                          "where(column<cte_0>(&Users::id) > column<cte_0>(&Users::id)))))));");
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{{enclosingCte("c.id"), SourceLocation{1, 101}, 4}, withWarning});
    }
    // The subquery reading the CTE may stand deeper, under one that does not read it.
    {
        const auto result =
            generateFull("WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x WHERE EXISTS (SELECT 1 FROM users "
                         "WHERE EXISTS (SELECT 1 FROM c AS z WHERE z.id > x.id));");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(column<cte_0>(&Users::id), from<cte_0>(), where(exists(select(1, "
                                          "from<Users>(), where(exists(select(1, where(column<cte_0>(&Users::id) > "
                                          "column<cte_0>(&Users::id))))))))));");
        REQUIRE(result.warnings ==
                std::vector<CodegenWarning>{{enclosingCte("x.id"), SourceLocation{1, 140}, 4}, withWarning});
    }
    // An uncorrelated subquery reads its own rows only.
    {
        const auto result = generateFull(
            "WITH c AS (SELECT id FROM users) SELECT x.id FROM c AS x WHERE x.id IN (SELECT y.id FROM c AS y);");
        REQUIRE(result.code == prologue + "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                          "select(column<cte_0>(&Users::id), where(in(column<cte_0>(&Users::id), "
                                          "select(column<cte_0>(&Users::id))))));");
        REQUIRE(result.warnings == std::vector<CodegenWarning>{withWarning});
    }
    // One CTE under one name each, and two CTEs, are no such FROM.
    REQUIRE(generateFull("WITH c AS (SELECT upper(name) AS nm FROM users) SELECT x.nm FROM c AS x;").warnings ==
            std::vector<CodegenWarning>{withWarning});
    REQUIRE(
        generateFull("WITH c AS (SELECT id FROM users), d AS (SELECT id FROM users) SELECT c.id FROM c, d;").warnings ==
        std::vector<CodegenWarning>{withWarning});
}

// The `>>=` name of a column list belongs to the result column of the driving SELECT, not to a
// subquery inside it, which came first and took it as `abs(select(&Users::id >>= c__y))`.
TEST_CASE("codegen: WITH names the result column of a CTE, not a subquery inside it") {
    REQUIRE(generate("WITH c(y) AS (SELECT abs((SELECT max(id) FROM users)) FROM users) SELECT y FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__y = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"y\").as(select(sqlite_orm::abs(select(max(&Users::id))) >>= c__y, "
            "from<Users>())), select(column<cte_0>(c__y)));");
    // Under an operator, where the subquery is quoted with `c()`, the name goes to the whole column too.
    REQUIRE(generate("WITH c(y) AS (SELECT (SELECT max(id) FROM users) + 1 FROM users) SELECT y FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__y = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"y\").as(select(c(select(max(&Users::id))) + 1 >>= c__y, "
            "from<Users>())), select(as_optional(column<cte_0>(c__y))));");
}

TEST_CASE("codegen: WITH legacy_colalias over a CTE read through a table alias names its member as indexed_typedef") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "legacy_colalias";
    const CodeGenResult result =
        generateWithPolicySuppressWithCteDp("WITH c AS (SELECT u.id FROM users u) SELECT id FROM c;", pol);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "auto rows = storage.with(cte<cte_0>(&Users::id).as(select(alias_column<alias_a<Users>>(&"
                           "Users::id))), select(column<cte_0>(&Users::id)));");
}

TEST_CASE("codegen: WITH indexed_typedef declares the C++20 table alias of the outer SELECT") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["table_alias_style"] = "cpp20";
    CodeGenResult codeGenResult = generateWithPolicy(
        "WITH c AS (SELECT id FROM users) SELECT u.name FROM users u WHERE u.id IN (SELECT id FROM c);",
        pol);
    REQUIRE(codeGenResult.code == "using namespace sqlite_orm::literals;\n"
                                  "using cte_0 = decltype(1_ctealias);\n"
                                  "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                                  "auto rows = storage.with(cte<cte_0>().as(select(&Users::id)), "
                                  "select(u->*&Users::name, from<u>(), "
                                  "where(in(u->*&Users::id, select(column<cte_0>(&Users::id))))));");
}

TEST_CASE("codegen: WITH cpp20_monikers DELETE declares the table alias of its subquery") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    CodeGenResult codeGenResult = generateWithPolicy(
        "WITH c AS (SELECT id FROM users) DELETE FROM users WHERE id IN (SELECT u.id FROM users u JOIN c ON c.id = "
        "u.id);",
        pol);
    REQUIRE(codeGenResult.code == "using namespace sqlite_orm::literals;\n"
                                  "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                                  "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                                  "storage.with(c_cte().as(select(&Users::id)), remove_all<Users>(where(in(&Users::id, "
                                  "select(u->*&Users::id, join<c_cte>(on(c_cte->*&Users::id == u->*&Users::id)))))));");
}

// Each column of a CTE's column list is declared as a `constexpr` alias variable named after the
// CTE and the column, so two column names C++ has one spelling for declare that variable twice —
// SQLite takes the CTE — and it is reported, anchored at the second name, in every style.
TEST_CASE("codegen: WITH - two CTE column names mapped to one alias variable are reported") {
    const auto result = generateFull("WITH cte(\"a-b\", \"a b\") AS (SELECT 1, 2) SELECT * FROM cte;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto cte__a_b = colalias_a{};\n"
                           "constexpr auto cte__a_b = colalias_b{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a-b\", \"a b\").as(select(columns(1 >>= cte__a_b, "
                           "2 >>= cte__a_b))), select(asterisk<cte_0>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CTE cte: column `a-b` is not a C++ identifier; the column alias declared for it is named after "
                 "`a_b`",
                 SourceLocation{1, 10},
                 5},
                {"CTE cte: columns `a-b` and `a b` are both named `a_b` in C++; the generated code declares their "
                 "column alias twice and does not compile",
                 SourceLocation{1, 17},
                 5},
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                 "sqlite_orm::literals` scope for `_ctealias`"}});
}

TEST_CASE("codegen: WITH legacy_colalias - two CTE column names mapped to one alias variable are reported") {
    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["with_cte_style"] = "legacy_colalias";
    const auto result =
        generateWithPolicySuppressWithCteDp("WITH cte(\"a-b\", \"a b\") AS (SELECT 1, 2) SELECT * FROM cte;", policy);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte = decltype(1_ctealias);\n"
                           "constexpr auto cte_a_b = colalias_a{};\n"
                           "constexpr auto cte_a_b = colalias_b{};\n"
                           "auto rows = storage.with(cte<cte>(\"a-b\", \"a b\").as(select(columns(1 >>= cte_a_b, "
                           "2 >>= cte_a_b))), select(asterisk<cte>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CTE cte: column `a-b` is not a C++ identifier; the column alias declared for it is named after "
                 "`a_b`",
                 SourceLocation{1, 10},
                 5},
                {"CTE cte: columns `a-b` and `a b` are both named `a_b` in C++; the generated code declares their "
                 "column alias twice and does not compile",
                 SourceLocation{1, 17},
                 5},
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                 "sqlite_orm::literals` scope for `_ctealias`"}});
}

TEST_CASE("codegen: WITH cpp20_monikers - two CTE column names mapped to one alias variable are reported") {
    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    const auto result =
        generateWithPolicySuppressWithCteDp("WITH cte(\"a-b\", \"a b\") AS (SELECT 1, 2) SELECT * FROM cte;", policy);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "constexpr orm_cte_moniker auto cte_cte = \"cte\"_cte;\n"
                           "constexpr orm_column_alias auto cte__a_b = \"a-b\"_col;\n"
                           "constexpr orm_column_alias auto cte__a_b = \"a b\"_col;\n"
                           "auto rows = storage.with(cte_cte(cte__a_b, cte__a_b).as(select(columns(1, 2))), "
                           "select(asterisk<cte_cte>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CTE cte: column `a-b` is not a C++ identifier; the column alias declared for it is named after "
                 "`a_b`",
                 SourceLocation{1, 10},
                 5},
                {"CTE cte: columns `a-b` and `a b` are both named `a_b` in C++; the generated code declares their "
                 "column alias twice and does not compile",
                 SourceLocation{1, 17},
                 5},
                {"WITH: cpp20_monikers requires C++20, SQLITE_ORM_WITH_CPP20_ALIASES, and matching sqlite_orm"},
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                 "sqlite_orm::literals` scope for `_ctealias`"}});
}

// Two CTE column names SQLite tells apart only by case are one name to SQLite, which renames the
// second `A:1` (card 752), so each is declared as its own alias variable, by its place in the column
// list. A reference to the name resolves the way SQLite resolves it, to the first of the two columns.
TEST_CASE("codegen: WITH - CTE column names differing only in case are declared apart") {
    const auto result = generateFull("WITH c(a, A) AS (SELECT 1, 2) SELECT a FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "constexpr auto c__a = colalias_a{};\n"
                           "constexpr auto c__A_1 = colalias_b{};\n"
                           "auto rows = storage.with(cte<cte_0>(\"a\", \"A:1\").as(select(columns(1 >>= c__a, 2 >>= "
                           "c__A_1))), select(column<cte_0>(c__a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                 "sqlite_orm::literals` scope for `_ctealias`"}});
}

TEST_CASE("codegen: WITH legacy_colalias - CTE column names differing only in case are declared apart") {
    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["with_cte_style"] = "legacy_colalias";
    const auto result = generateWithPolicySuppressWithCteDp("WITH c(a, A) AS (SELECT 1, 2) SELECT a FROM c;", policy);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using c = decltype(1_ctealias);\n"
                           "constexpr auto c_a = colalias_a{};\n"
                           "constexpr auto c_A_1 = colalias_b{};\n"
                           "auto rows = storage.with(cte<c>(\"a\", \"A:1\").as(select(columns(1 >>= c_a, 2 >>= "
                           "c_A_1))), select(column<c>(c_a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                 "sqlite_orm::literals` scope for `_ctealias`"}});
}

TEST_CASE("codegen: WITH cpp20_monikers - CTE column names differing only in case are declared apart") {
    CodeGenPolicy policy;
    policy.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    const auto result = generateWithPolicySuppressWithCteDp("WITH c(a, A) AS (SELECT 1, 2) SELECT a FROM c;", policy);
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                           "constexpr orm_column_alias auto c__a = \"a\"_col;\n"
                           "constexpr orm_column_alias auto c__A_1 = \"A:1\"_col;\n"
                           "auto rows = storage.with(c_cte(c__a, c__A_1).as(select(columns(1, 2))), "
                           "select(c_cte->*c__a));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"WITH: cpp20_monikers requires C++20, SQLITE_ORM_WITH_CPP20_ALIASES, and matching sqlite_orm"},
                {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
                 "sqlite_orm::literals` scope for `_ctealias`"}});
}

namespace {
    const std::string kCteSelectPlaceholder = "/* WITH: CTE SELECT not mapped to sqlite_orm */";
    const std::string kGroupBySubqueryWarning = "GROUP BY in subquery is not yet mapped to sqlite_orm select(...)";

    CodegenWarning cteSelectNotMapped(std::string_view cteName, SourceLocation location, size_t length) {
        return CodegenWarning{"the SELECT of CTE " + std::string(cteName) +
                                  " is not mapped to a sqlite_orm select(...) subexpression, so the statement "
                                  "reading it is not generated",
                              location,
                              length};
    }
}

// Without storage.with() nothing declares a CTE, so a statement whose CTE body has no select(...)
// form stands as a placeholder of its own rather than reading `C`, a struct no schema declares.
// SQLite runs every one of these (checked on sqlite3 3.51.0).
TEST_CASE("codegen: WITH - a CTE body with GROUP BY placeholds the statement") {
    const auto result = generateFull("WITH c AS (SELECT count(*) FROM users GROUP BY name) SELECT * FROM c;");
    REQUIRE(result.code == kCteSelectPlaceholder);
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{kGroupBySubqueryWarning}, cteSelectNotMapped("c", SourceLocation{1, 12}, 40)});
    REQUIRE(result.decisionPoints.empty());
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: WITH - a CTE body with HAVING and no GROUP BY placeholds the statement") {
    const auto result = generateFull("WITH c AS (SELECT count(*) FROM users HAVING count(*) > 1) SELECT * FROM c;");
    REQUIRE(result.code == kCteSelectPlaceholder);
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"HAVING without GROUP BY in subquery is not mapped to sqlite_orm select(...)"},
                                        cteSelectNotMapped("c", SourceLocation{1, 12}, 46)});
    REQUIRE(result.decisionPoints.empty());
    REQUIRE(result.errors.empty());
}

// The first CTE maps and offers a decision point of its own; it is dropped with the statement,
// since none of the code it was made for is generated.
TEST_CASE("codegen: WITH - one unmapped CTE of two placeholds the statement") {
    const auto result = generateFull(
        "WITH c AS (SELECT id FROM users), d AS (SELECT name FROM users GROUP BY name) SELECT * FROM c, d;");
    REQUIRE(result.code == kCteSelectPlaceholder);
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{kGroupBySubqueryWarning}, cteSelectNotMapped("d", SourceLocation{1, 41}, 36)});
    REQUIRE(result.decisionPoints.empty());
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: WITH - an unmapped CTE body placeholds a DML statement") {
    const auto result =
        generateFull("WITH c AS (SELECT name FROM users GROUP BY name) INSERT INTO users (name) SELECT name FROM c;");
    REQUIRE(result.code == kCteSelectPlaceholder);
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{kGroupBySubqueryWarning}, cteSelectNotMapped("c", SourceLocation{1, 12}, 36)});
    REQUIRE(result.decisionPoints.empty());
    REQUIRE(result.errors.empty());
}

// A CTE shadows a table of the same name, so dropping the WITH would read the table instead — code
// that compiles and answers other rows.
TEST_CASE("codegen: WITH - an unmapped CTE body shadowing a table placeholds the statement") {
    const auto result = generateLastOfBatch("CREATE TABLE users (id INTEGER, name TEXT);\n"
                                            "CREATE TABLE t (z INTEGER);\n"
                                            "WITH t AS (SELECT name FROM users GROUP BY name) SELECT * FROM t;");
    REQUIRE(result.code == kCteSelectPlaceholder);
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{kGroupBySubqueryWarning}, cteSelectNotMapped("t", SourceLocation{3, 12}, 36)});
    REQUIRE(result.decisionPoints.empty());
    REQUIRE(result.errors.empty());
}

// sqlite_orm reads the columns of a CTE off its driving SELECT with `extract_colref_expressions`,
// which has no overload for a `distinct_t`: `distinct(columns(...))` stood as one column there and
// the CTE over it failed to compile with "tuple index must be in range" (card 644), a single column
// under an alias or a CTE column list failed the same way or found no column at run time. Those
// forms leave the statement out; the DISTINCT over one unaliased column, and a DISTINCT in an arm
// after the driving one, are generated (runtime cases in codegen_tests_runtime_values.cpp). SQLite
// runs every one of these (checked on sqlite3 3.51.0).
TEST_CASE("codegen: WITH - a DISTINCT driving SELECT sqlite_orm cannot read placeholds the statement") {
    const auto distinctWarning = [](SourceLocation location, size_t length) {
        return CodegenWarning{"DISTINCT in the driving SELECT of a CTE is mapped to sqlite_orm only over a single "
                              "result column with no alias and no CTE column list: sqlite_orm reads the columns of a "
                              "CTE with extract_colref_expressions(), which declares no overload for distinct(...)",
                              location,
                              length};
    };
    const std::vector<std::pair<std::string, std::vector<CodegenWarning>>> cases{
        {"WITH c AS (SELECT DISTINCT x.id, x.name, x.nick FROM users AS x) SELECT * FROM c;",
         {distinctWarning(SourceLocation{1, 12}, 52), cteSelectNotMapped("c", SourceLocation{1, 12}, 52)}},
        {"WITH c AS (SELECT DISTINCT * FROM users) SELECT * FROM c;",
         {distinctWarning(SourceLocation{1, 12}, 28), cteSelectNotMapped("c", SourceLocation{1, 12}, 28)}},
        {"WITH c AS (SELECT DISTINCT name AS a FROM users) SELECT a FROM c;",
         {distinctWarning(SourceLocation{1, 12}, 36), cteSelectNotMapped("c", SourceLocation{1, 12}, 36)}},
        {"WITH c(k) AS (SELECT DISTINCT name FROM users) SELECT k FROM c;",
         {distinctWarning(SourceLocation{1, 15}, 31), cteSelectNotMapped("c", SourceLocation{1, 15}, 31)}},
        {"WITH c AS (SELECT DISTINCT name, nick FROM users UNION SELECT name, nick FROM users) SELECT * FROM c;",
         {distinctWarning(SourceLocation{1, 12}, 37), cteSelectNotMapped("c", SourceLocation{1, 12}, 72)}},
    };
    for (const auto& [sql, warnings]: cases) {
        INFO(sql);
        const auto result = generateFull(sql);
        REQUIRE(result.code == kCteSelectPlaceholder);
        REQUIRE(result.warnings == warnings);
        REQUIRE(result.decisionPoints.empty());
        REQUIRE(result.errors.empty());
    }

    // `x.*` is spelled out from the columns the batch declares (card 640), and those are several.
    const auto star = generateLastOfBatch("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, nick TEXT);\n"
                                          "WITH c AS (SELECT DISTINCT x.* FROM users AS x) SELECT * FROM c;");
    REQUIRE(star.code == kCteSelectPlaceholder);
    REQUIRE(star.warnings == std::vector<CodegenWarning>{distinctWarning(SourceLocation{2, 12}, 35),
                                                         cteSelectNotMapped("c", SourceLocation{2, 12}, 35)});

    REQUIRE(generate("WITH c AS (SELECT DISTINCT name FROM users) SELECT name FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&Users::name).as(select(distinct(&Users::name))), "
            "select(column<cte_0>(&Users::name)));");
    REQUIRE(generate("WITH c AS (SELECT name, nick FROM users UNION SELECT DISTINCT name, nick FROM users) SELECT * "
                     "FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(union_(select(columns(&Users::name, &Users::nick)), "
            "select(distinct(columns(&Users::name, &Users::nick))))), select(asterisk<cte_0>()));");
}

// sqlite_orm's select(...) embeds no CTE, and dropping the WITH clause would leave the SELECT
// reading the CTE as a table, so a SELECT with a WITH of its own is not mapped. SQLite takes one as
// the source of an INSERT and as the body of a view (checked on sqlite3 3.51.0).
TEST_CASE("codegen: a WITH in the SELECT an INSERT reads from leaves the INSERT unmapped") {
    const auto result = generateFull("INSERT INTO users (name) WITH c AS (SELECT name FROM users) SELECT name FROM c;");
    REQUIRE(result.code == "/* INSERT ... SELECT: inner SELECT not mapped to sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"nested WITH in subquery: sqlite_orm select(...) cannot embed CTEs, so the SELECT is not mapped"},
                {"the SELECT an INSERT reads from is not mapped to sqlite_orm codegen", SourceLocation{1, 26}, 53}});
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: a WITH in the body of a view leaves the view ungenerated") {
    const auto result = generateLastOfBatch("CREATE TABLE users (id INTEGER, name TEXT);\n"
                                            "CREATE VIEW v AS WITH c AS (SELECT name FROM users) SELECT name FROM c;");
    REQUIRE(result.code == "/* CREATE VIEW v \xe2\x80\x94 not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"nested WITH in subquery: sqlite_orm select(...) cannot embed CTEs, so the SELECT is not mapped"},
                {"CREATE VIEW v: SELECT is not supported for sqlite_orm code generation"}});
    REQUIRE(result.errors.empty());
}

// Single quotes inside a double-quoted name are part of the name: SQLite names this CTE `'a'` and
// its column `'x'`, and the literals addressing them keep the quotes.
TEST_CASE("codegen: WITH name and column whose single quotes are part of the name - indexed_typedef") {
    REQUIRE(generate("WITH \"'a'\"(\"'x'\") AS (SELECT 1) SELECT \"'x'\" FROM \"'a'\";") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto _a____x_ = colalias_a{};\n"
            "auto rows = storage.with(cte<cte_0>(\"'x'\").as(select(1 >>= _a____x_)), "
            "select(column<cte_0>(_a____x_)));");
}

TEST_CASE("codegen: WITH name and column whose single quotes are part of the name - cpp20_monikers") {
    CodeGenPolicy pol;
    pol.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    REQUIRE(generateWithPolicy("WITH \"'a'\"(\"'x'\") AS (SELECT 1) SELECT \"'a'\".\"'x'\" FROM \"'a'\";", pol).code ==
            "using namespace sqlite_orm::literals;\n"
            "constexpr orm_cte_moniker auto _a__cte = \"'a'\"_cte;\n"
            "constexpr orm_column_alias auto _a____x_ = \"'x'\"_col;\n"
            "auto rows = storage.with(_a__cte(_a____x_).as(select(1)), select(_a__cte->*_a____x_));");
}

// A CTE whose columns sqlite2orm cannot see: the reference is written as a column<cte> literal.
TEST_CASE("codegen: WITH column whose single quotes are part of the name - column<cte> literal") {
    REQUIRE(generate("WITH c AS (VALUES(1)) SELECT \"'x'\", c.\"'y'\" FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(1)), "
            "select(columns(column<cte_0>(\"'x'\"), column<cte_0>(\"'y'\"))));");
}

// A star over a table alias in the driving SELECT of a CTE is spelled out from the columns the
// batch declares (card 640, runtime cases in codegen_tests_runtime_values.cpp). Where it declares
// none, the star stays `asterisk<alias_a<T>>()`, which sqlite_orm does not compile in a CTE, and
// the warning underlines the star that needs its columns spelled out.
TEST_CASE("codegen: a star over a table alias in a CTE over an undeclared table is underlined") {
    const std::string starWarning =
        " in a CTE reads a table through its alias, and the batch does not declare the columns of every source it "
        "reads: sqlite_orm does not compile asterisk<alias_a<T>>() in a CTE (it looks the columns up with pick_table, "
        "and an alias is no table), so the columns have to be spelled out";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const auto qualified = generateFull("WITH c AS (SELECT x.* FROM users AS x) SELECT * FROM c;");
    REQUIRE(qualified.code == "using namespace sqlite_orm::literals;\n"
                              "using cte_0 = decltype(1_ctealias);\n"
                              "auto rows = storage.with(cte<cte_0>().as(select(asterisk<alias_a<Users>>())), "
                              "select(asterisk<cte_0>()));");
    REQUIRE(qualified.warnings ==
            std::vector<CodegenWarning>{{"`x.*`" + starWarning, SourceLocation{1, 19}, 3}, {withWarning}});
    // A bare `*` has no node of its own, so the warning underlines the SELECT it stands in.
    const auto bare =
        generateFull("WITH c AS (SELECT * FROM users AS x JOIN users ON users.id = x.id) SELECT * FROM c;");
    REQUIRE(bare.code == "using namespace sqlite_orm::literals;\n"
                         "using cte_0 = decltype(1_ctealias);\n"
                         "auto rows = storage.with(cte<cte_0>().as(select(asterisk<alias_a<Users>>(), "
                         "join<Users>(on(c(&Users::id) == alias_column<alias_a<Users>>(&Users::id))))), "
                         "select(asterisk<cte_0>()));");
    REQUIRE(bare.warnings ==
            std::vector<CodegenWarning>{{"`*`" + starWarning, SourceLocation{1, 12}, 54}, {withWarning}});
}

// A bare `*` over a join in the driving SELECT of a CTE is spelled out source by source, the way
// SQLite expands it (card 649, runtime cases in codegen_tests_runtime_values.cpp): written as
// `asterisk<T>()` of the leading source it gave the CTE the columns of that source alone.
TEST_CASE("codegen: a bare star over a join in a CTE is spelled out source by source") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    // SQLite names the second `name` column `name:1`, which the CTE declares as its column list (card 742).
    const std::string renamedPrefix = prefix + "constexpr auto c__id = colalias_a{};\n"
                                               "constexpr auto c__name = colalias_b{};\n"
                                               "constexpr auto c__tag = colalias_c{};\n"
                                               "constexpr auto c__oid = colalias_d{};\n"
                                               "constexpr auto c__uid = colalias_e{};\n"
                                               "constexpr auto c__name_1 = colalias_f{};\n"
                                               "constexpr auto c__amount = colalias_g{};\n";
    const std::string renamedCte = "cte<cte_0>(\"id\", \"name\", \"tag\", \"oid\", \"uid\", \"name:1\", \"amount\")";
    const std::string renamedOrdersColumns =
        "&Orders::oid >>= c__oid, &Orders::uid >>= c__uid, &Orders::name >>= c__name_1, &Orders::amount >>= c__amount)";
    const std::string renamedColumns =
        "select(columns(&Users::id >>= c__id, &Users::name >>= c__name, &Users::tag >>= c__tag, " +
        renamedOrdersColumns;
    const std::string renamedAliasColumns =
        "select(columns(alias_column<alias_a<Users>>(&Users::id) >>= c__id, alias_column<alias_a<Users>>(&Users::name) "
        ">>= c__name, alias_column<alias_a<Users>>(&Users::tag) >>= c__tag, " +
        renamedOrdersColumns;
    const auto usingJoin =
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM users LEFT JOIN orders USING(name)) SELECT * FROM c;");
    REQUIRE(usingJoin.code ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name, &Users::tag, "
                     "&Orders::oid, &Orders::uid, &Orders::amount), left_join<Orders>(using_(&Orders::name)))), "
                     "select(asterisk<cte_0>()));");
    REQUIRE(usingJoin.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto onJoin = generateLastOfBatch(
        schema + "WITH c AS (SELECT * FROM users JOIN orders ON orders.uid = users.id) SELECT * FROM c;");
    REQUIRE(onJoin.code == renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(" + renamedColumns +
                               ", join<Orders>(on(c(&Orders::uid) == &Users::id)))), select(asterisk<cte_0>()));");
    REQUIRE(onJoin.warnings == std::vector<CodegenWarning>{{withWarning}});
    // An alias no column reads through used to fall out of the FROM along with the joined columns.
    const auto aliased = generateLastOfBatch(
        schema + "WITH c AS (SELECT * FROM users AS x LEFT JOIN orders ON orders.uid = x.id) SELECT * FROM c;");
    REQUIRE(aliased.code ==
            renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(" + renamedAliasColumns +
                ", left_join<Orders>(on(c(&Orders::uid) == alias_column<alias_a<Users>>(&Users::id))))), "
                "select(asterisk<cte_0>()));");
    const auto natural =
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM users NATURAL JOIN orders) SELECT * FROM c;");
    REQUIRE(natural.code ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name, &Users::tag, "
                     "&Orders::oid, &Orders::uid, &Orders::amount), natural_join<Orders>())), "
                     "select(asterisk<cte_0>()));");
    const auto comma = generateLastOfBatch(
        schema + "WITH c AS (SELECT * FROM users, orders WHERE orders.uid = users.id) SELECT * FROM c;");
    REQUIRE(comma.code == renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(" + renamedColumns +
                              ", cross_join<Orders>(), where(c(&Orders::uid) == &Users::id))), "
                              "select(asterisk<cte_0>()));");
    // One source alone keeps its asterisk.
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (SELECT * FROM users) SELECT * FROM c;").code ==
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(select(asterisk<Users>())), select(asterisk<cte_0>()));");
}

// Where the batch does not declare the columns of a joined source the star stays, and the warning
// underlines the SELECT it stands in: the CTE leaves the columns of the joined sources out.
TEST_CASE("codegen: a bare star over a join of an undeclared table in a CTE is underlined") {
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const auto result =
        generateFull("WITH c AS (SELECT * FROM users JOIN orders ON orders.uid = users.id) SELECT * FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "auto rows = storage.with(cte<cte_0>().as(select(asterisk<Users>(), "
                           "join<Orders>(on(c(&Orders::uid) == &Users::id)))), select(asterisk<cte_0>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"`*` over a join in a CTE reads a source whose columns the batch does not "
                                         "declare: asterisk<T>() stands for the leading source alone, so the CTE "
                                         "leaves out the columns of the sources joined to it",
                                         SourceLocation{1, 12},
                                         56},
                                        {withWarning}});
}

// A bare `*` over a CTE joined to a table stands for the columns the CTE names beside those of the
// table, the way a join of tables is spelled out (card 726, runtime rows in
// codegen_tests_runtime_values.cpp): `asterisk<Orders>()` read the columns of `orders` alone, on
// either side of the join, where the warning said the leading source.
TEST_CASE("codegen: a bare star over a CTE joined to a table is spelled out source by source") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const auto leading = generateLastOfBatch(
        schema + "WITH c AS (SELECT id, name FROM users) SELECT * FROM c JOIN orders ON orders.uid = c.id;");
    REQUIRE(leading.code == prefix +
                                "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
                                "select(columns(column<cte_0>(&Users::id), column<cte_0>(&Users::name), &Orders::oid, "
                                "&Orders::uid, &Orders::name, &Orders::amount), join<Orders>(on(c(&Orders::uid) == "
                                "column<cte_0>(&Users::id)))));");
    REQUIRE(leading.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto joined = generateLastOfBatch(
        schema + "WITH c AS (SELECT id, name FROM users) SELECT * FROM orders JOIN c ON orders.uid = c.id;");
    REQUIRE(joined.code ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
                     "select(columns(&Orders::oid, &Orders::uid, &Orders::name, &Orders::amount, "
                     "column<cte_0>(&Users::id), column<cte_0>(&Users::name)), join<cte_0>(on(c(&Orders::uid) == "
                     "column<cte_0>(&Users::id)))));");
    REQUIRE(joined.warnings == std::vector<CodegenWarning>{{withWarning}});
    // In the body of another CTE the star is spelled out the same way.
    const auto body = generateLastOfBatch(schema + "WITH c AS (SELECT id, tag FROM users), d AS (SELECT * FROM c "
                                                   "JOIN orders ON orders.uid = c.id) SELECT * FROM d;");
    REQUIRE(body.code ==
            prefix +
                "using cte_1 = decltype(2_ctealias);\n"
                "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&Users::id, &Users::tag))), "
                "cte<cte_1>().as(select(columns(column<cte_0>(&Users::id), column<cte_0>(&Users::tag), &Orders::oid, "
                "&Orders::uid, &Orders::name, &Orders::amount), join<Orders>(on(c(&Orders::uid) == "
                "column<cte_0>(&Users::id)))))), select(asterisk<cte_1>()));");
    REQUIRE(body.warnings == std::vector<CodegenWarning>{{withWarning}});
}

// A CTE that does not name every column keeps the star, which reads one source alone, and the
// warning says so without naming which.
TEST_CASE("codegen: a bare star over a CTE with an unnamed column joined to a table is underlined") {
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const auto result =
        generateFull("WITH c AS (SELECT id, name || '!' FROM users) SELECT * FROM c JOIN orders ON orders.uid = c.id;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, c(&Users::name) || "
                           "\"!\"))), select(asterisk<Orders>(), join<Orders>(on(c(&Orders::uid) == "
                           "column<cte_0>(&Users::id)))));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{joinStarWarning(SourceLocation{1, 47}, 48), {withWarning}});
}

// A CTE renaming a column it reads by `AS` names it by the member in the SQL sqlite_orm writes,
// `id` for `id AS uid`, so a join matching columns by name - `USING (uid)`, `NATURAL` - failed to
// prepare or matched no column and answered every pair of rows (card 741, runtime rows in
// codegen_tests_runtime_values.cpp). Such a CTE declares the names SQLite gives its columns as its
// column list; joined `ON`, it keeps its code.
TEST_CASE("codegen: a CTE renaming a column joined by column names declares its column list") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string listed = "constexpr auto c__uid = colalias_a{};\n"
                               "constexpr auto c__tag = colalias_b{};\n";
    const std::string listedCte =
        "cte<cte_0>(\"uid\", \"tag\").as(select(columns(&Users::id >>= c__uid, &Users::tag >>= c__tag)))";
    const auto leading = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT c.uid, c.tag, orders.oid FROM c JOIN orders "
                 "USING (uid);");
    REQUIRE(leading.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                                ", select(columns(column<cte_0>(c__uid), column<cte_0>(c__tag), &Orders::oid), "
                                "join<Orders>(using_(&Orders::uid))));");
    REQUIRE(leading.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto joined =
        generateLastOfBatch(schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT * FROM orders JOIN c USING "
                                     "(uid);");
    REQUIRE(joined.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                               ", select(columns(&Orders::oid, &Orders::uid, &Orders::name, &Orders::amount, "
                               "column<cte_0>(c__tag)), join<cte_0>(using_(&Orders::uid))));");
    REQUIRE(joined.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto natural = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT * FROM c NATURAL JOIN orders;");
    REQUIRE(natural.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                                ", select(columns(column<cte_0>(c__uid), column<cte_0>(c__tag), &Orders::oid, "
                                "&Orders::name, &Orders::amount), natural_join<Orders>()));");
    REQUIRE(natural.warnings == std::vector<CodegenWarning>{{withWarning}});
    // The body of a later CTE joining it by name asks for the list as well.
    const auto body =
        generateLastOfBatch(schema + "WITH c AS (SELECT id AS uid, tag FROM users), d AS (SELECT "
                                     "c.tag, orders.oid FROM c JOIN orders USING (uid)) SELECT * FROM d;");
    REQUIRE(body.code == prefix + "using cte_1 = decltype(2_ctealias);\n" + listed +
                             "auto rows = storage.with(std::make_tuple(" + listedCte +
                             ", cte<cte_1>().as(select(columns(column<cte_0>(c__tag), &Orders::oid), "
                             "join<Orders>(using_(&Orders::uid))))), select(asterisk<cte_1>()));");
    REQUIRE(body.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto on = generateLastOfBatch(schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT c.tag FROM c "
                                                 "JOIN orders ON orders.uid = c.uid;");
    REQUIRE(on.code == prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::tag))), "
                                "select(column<cte_0>(&Users::tag), join<Orders>(on(c(&Orders::uid) == "
                                "column<cte_0>(&Users::id)))));");
    REQUIRE(on.warnings == std::vector<CodegenWarning>{{withWarning}});
}

// The join by name may stand in a subquery - `IN (…)`, a scalar one - and the CTE it joins may only
// read the renaming one, `d AS (SELECT uid, tag FROM c)`, which names its column `id` as well: the
// list is declared there too (card 741, runtime rows in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: a CTE renaming a column joined by column names in a subquery or a later CTE declares its list") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string listed = "constexpr auto c__uid = colalias_a{};\n"
                               "constexpr auto c__tag = colalias_b{};\n";
    const std::string listedCte =
        "cte<cte_0>(\"uid\", \"tag\").as(select(columns(&Users::id >>= c__uid, &Users::tag >>= c__tag)))";
    const auto in = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT users.id FROM users WHERE users.tag IN (SELECT "
                 "c.tag FROM c NATURAL JOIN orders WHERE orders.oid = 11);");
    REQUIRE(in.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                           ", select(&Users::id, from<Users>(), where(in(&Users::tag, select(column<cte_0>(c__tag), "
                           "natural_join<Orders>(), where(c(&Orders::oid) == 11))))));");
    REQUIRE(in.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto scalar = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT users.id, (SELECT orders.oid FROM c JOIN orders "
                 "USING (uid) WHERE c.tag = 't2') FROM users;");
    REQUIRE(scalar.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                               ", select(columns(&Users::id, select(&Orders::oid, join<Orders>(using_(&Orders::uid)), "
                               "where(column<cte_0>(c__tag) == \"t2\"))), from<Users>()));");
    REQUIRE(scalar.warnings == std::vector<CodegenWarning>{{withWarning}});
    const std::string chained = prefix + "using cte_1 = decltype(2_ctealias);\n"
                                         "constexpr auto d__uid = colalias_a{};\n"
                                         "constexpr auto d__tag = colalias_b{};\n"
                                         "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns("
                                         "&Users::id, &Users::tag))), cte<cte_1>(\"uid\", \"tag\").as(select("
                                         "columns(column<cte_0>(&Users::id) >>= d__uid, column<cte_0>(&Users::tag) "
                                         ">>= d__tag)))), select(columns(column<cte_1>(d__tag), &Orders::oid), ";
    const auto chainUsing =
        generateLastOfBatch(schema + "WITH c AS (SELECT id AS uid, tag FROM users), d AS (SELECT uid, tag FROM c) "
                                     "SELECT d.tag, orders.oid FROM d JOIN orders USING (uid);");
    REQUIRE(chainUsing.code == chained + "join<Orders>(using_(&Orders::uid))));");
    REQUIRE(chainUsing.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto chainNatural =
        generateLastOfBatch(schema + "WITH c AS (SELECT id AS uid, tag FROM users), d AS (SELECT uid, tag FROM c) "
                                     "SELECT d.tag, orders.oid FROM d NATURAL JOIN orders;");
    REQUIRE(chainNatural.code == chained + "natural_join<Orders>()));");
    REQUIRE(chainNatural.warnings == std::vector<CodegenWarning>{{withWarning}});
}

// The join by name may stand in a subquery of an INSERT, an UPDATE or a DELETE under WITH as well: the
// CTE without its list left the DELETE to remove every row and the UPDATE to fail to prepare (card 741,
// runtime rows in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: a CTE renaming a column joined by column names in a DML statement declares its list") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::vector<CodegenWarning> warnings{
        {"WITH … DML: second argument omits the `storage.` prefix (sqlite_orm::with / with_recursive)"},
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__uid = colalias_a{};\n"
                               "constexpr auto c__tag = colalias_b{};\n"
                               "storage.with(cte<cte_0>(\"uid\", \"tag\").as(select(columns(&Users::id >>= c__uid, "
                               "&Users::tag >>= c__tag))), ";
    const auto deleted = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) DELETE FROM orders WHERE orders.oid IN (SELECT "
                 "orders.oid FROM c NATURAL JOIN orders WHERE c.tag = 't1');");
    REQUIRE(deleted.code == prefix + "remove_all<Orders>(where(in(&Orders::oid, select(&Orders::oid, "
                                     "natural_join<Orders>(), where(column<cte_0>(c__tag) == \"t1\"))))));");
    REQUIRE(deleted.warnings == warnings);
    const auto updated = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) UPDATE orders SET amount = 0 WHERE orders.oid IN "
                 "(SELECT orders.oid FROM c JOIN orders USING (uid) WHERE c.tag = 't2');");
    REQUIRE(updated.code == prefix + "update_all(set(c(&Orders::amount) = 0), where(in(&Orders::oid, select("
                                     "&Orders::oid, join<Orders>(using_(&Orders::uid)), where(column<cte_0>(c__tag) "
                                     "== \"t2\"))))));");
    REQUIRE(updated.warnings == warnings);
    const auto inserted = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) INSERT INTO orders (uid, name, amount) SELECT c.uid, "
                 "c.tag, orders.amount + 100 FROM c JOIN orders USING (uid) WHERE orders.oid = 11;");
    REQUIRE(inserted.code == prefix + "insert(into<Orders>(), columns(&Orders::uid, &Orders::name, &Orders::amount), "
                                      "select(columns(column<cte_0>(c__uid), column<cte_0>(c__tag), c(&Orders::amount) "
                                      "+ 100), join<Orders>(using_(&Orders::uid)), where(c(&Orders::oid) == 11))));");
    REQUIRE(inserted.warnings == warnings);
}

// `natural_join<alias_a<T>>()` writes a plain `NATURAL JOIN "t"`, so the columns of its source name
// the plain table. Under a query reading that table plainly too, a correlated column of it came out
// the same as the nearer one, `WHERE "orders"."oid" = "orders"."oid"`, and the FROM sqlite_orm
// infers lost the CTE before the join - `SQL logic error` (card 773). There the join keeps its alias
// as `join<alias_a<T>>(on(…))` over the columns it matches on, `on(true)` where it matches on none,
// and the FROM is written out; with no such enclosing query a source the code does not name is
// written out beside `natural_join<alias_a<T>>()` (runtime rows in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: a NATURAL join of an aliased table under a query reading that table writes its alias") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::vector<CodegenWarning> withWarnings{
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string listed = "constexpr auto c__uid = colalias_a{};\n"
                               "constexpr auto c__tag = colalias_b{};\n";
    const std::string listedCte =
        "cte<cte_0>(\"uid\", \"tag\").as(select(columns(&Users::id >>= c__uid, &Users::tag >>= c__tag)))";
    const auto exists = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT orders.oid FROM orders WHERE EXISTS (SELECT 1 "
                 "FROM c NATURAL JOIN orders AS v WHERE v.oid = orders.oid AND c.tag = 't1');");
    REQUIRE(exists.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                               ", select(&Orders::oid, from<Orders>(), where(exists(select(1, from<cte_0>(), "
                               "join<alias_a<Orders>>(on(column<cte_0>(c__uid) == "
                               "alias_column<alias_a<Orders>>(&Orders::uid))), "
                               "where(alias_column<alias_a<Orders>>(&Orders::oid) == &Orders::oid and "
                               "column<cte_0>(c__tag) == \"t1\"))))));");
    REQUIRE(exists.warnings == withWarnings);
    const auto none = generateLastOfBatch(
        schema + "WITH c AS (SELECT tag AS t FROM users) SELECT orders.oid FROM orders WHERE EXISTS (SELECT 1 FROM c "
                 "NATURAL JOIN orders AS v WHERE v.oid = orders.oid AND c.t = 't2');");
    REQUIRE(none.code == prefix + "constexpr auto c__t = colalias_a{};\n" +
                             "auto rows = storage.with(cte<cte_0>(\"t\").as(select(&Users::tag >>= c__t)), "
                             "select(&Orders::oid, from<Orders>(), where(exists(select(1, from<cte_0>(), "
                             "join<alias_a<Orders>>(on(true)), where(alias_column<alias_a<Orders>>(&Orders::oid) == "
                             "&Orders::oid and column<cte_0>(c__t) == \"t2\"))))));");
    REQUIRE(none.warnings == withWarnings);
    const auto table =
        generateLastOfBatch(schema + "SELECT orders.oid FROM orders WHERE EXISTS (SELECT 1 FROM users NATURAL JOIN "
                                     "orders AS v WHERE v.oid = orders.oid AND users.tag = 't2');");
    REQUIRE(table.code == "auto rows = storage.select(&Orders::oid, from<Orders>(), where(exists(select(1, "
                          "from<Users>(), join<alias_a<Orders>>(on(c(&Users::name) == "
                          "alias_column<alias_a<Orders>>(&Orders::name))), "
                          "where(alias_column<alias_a<Orders>>(&Orders::oid) == &Orders::oid and c(&Users::tag) == "
                          "\"t2\")))));");
    REQUIRE(table.warnings.empty());
    const auto plain =
        generateLastOfBatch(schema + "SELECT v.oid FROM users NATURAL JOIN orders AS v WHERE v.amount > 5;");
    REQUIRE(plain.code == "auto rows = storage.select(&Orders::oid, from<Users>(), natural_join<alias_a<Orders>>(), "
                          "where(c(&Orders::amount) > 5));");
    REQUIRE(plain.warnings.empty());
    const auto overCte = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid FROM c NATURAL JOIN orders AS v;");
    REQUIRE(overCte.code == prefix + listed + "auto rows = storage.with(" + listedCte +
                                ", select(&Orders::oid, from<cte_0>(), natural_join<alias_a<Orders>>()));");
    REQUIRE(overCte.warnings == withWarnings);
}

// The same join in a subquery of a DELETE or an UPDATE: the statement reads the table it changes
// plainly, and with no FROM of its own it was not seen as reading it - `natural_join<alias_a<W>>()`
// beside the CTE named the row being changed, and every row was deleted or updated (card 773,
// runtime rows in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: a NATURAL join of an aliased table in a subquery of a DELETE or an UPDATE writes its alias") {
    const std::string schema = "CREATE TABLE u (id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); "
                               "CREATE TABLE w (k INTEGER NOT NULL, y TEXT NOT NULL); ";
    const std::vector<CodegenWarning> warnings{
        {"WITH … DML: second argument omits the `storage.` prefix (sqlite_orm::with / with_recursive)"},
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__k = colalias_a{};\n"
                               "constexpr auto c__x = colalias_b{};\n"
                               "storage.with(cte<cte_0>(\"k\", \"x\").as(select(columns(&U::id >>= c__k, &U::x >>= "
                               "c__x))), ";
    const std::string join =
        "from<cte_0>(), join<alias_a<W>>(on(column<cte_0>(c__k) == alias_column<alias_a<W>>(&W::k))), ";
    const auto deleted =
        generateLastOfBatch(schema + "WITH c AS (SELECT id AS k, x FROM u) DELETE FROM w WHERE EXISTS (SELECT 1 FROM c "
                                     "NATURAL JOIN w AS v WHERE v.y = w.y);");
    REQUIRE(deleted.code == prefix + "remove_all<W>(where(exists(select(1, " + join +
                                "where(alias_column<alias_a<W>>(&W::y) == &W::y))))));");
    REQUIRE(deleted.warnings == warnings);
    const auto updated = generateLastOfBatch(schema + "WITH c AS (SELECT id AS k, x FROM u) UPDATE w SET y = y || 'z' "
                                                      "WHERE EXISTS (SELECT 1 FROM c NATURAL JOIN w AS v WHERE v.y = "
                                                      "w.y);");
    REQUIRE(updated.code == prefix + "update_all(set(c(&W::y) = c(&W::y) || \"z\"), where(exists(select(1, " + join +
                                "where(alias_column<alias_a<W>>(&W::y) == &W::y))))));");
    REQUIRE(updated.warnings == warnings);
    const auto in = generateLastOfBatch(schema + "WITH c AS (SELECT id AS k, x FROM u) DELETE FROM w WHERE w.k IN "
                                                 "(SELECT v.k FROM c NATURAL JOIN w AS v WHERE v.y <> w.y);");
    REQUIRE(in.code == prefix + "remove_all<W>(where(in(&W::k, select(alias_column<alias_a<W>>(&W::k), " + join +
                           "where(alias_column<alias_a<W>>(&W::y) != &W::y))))));");
    REQUIRE(in.warnings == warnings);
}

// The other way round: a subquery reading the table plainly under a NATURAL join of it aliased. The
// subquery's `orders.uid` and the correlated `v.uid` both came out as `"orders"."uid"`, the nearer
// row's, and the query found no row (card 780). The join keeps its alias the same way; a subquery
// reading the table through an alias of its own leaves `natural_join<alias_a<T>>()` as it was
// (runtime rows in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: a NATURAL join of an aliased table a subquery reads past that table writes its alias") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::vector<CodegenWarning> withWarnings{
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__uid = colalias_a{};\n"
                               "constexpr auto c__tag = colalias_b{};\n";
    const std::string listedCte =
        "cte<cte_0>(\"uid\", \"tag\").as(select(columns(&Users::id >>= c__uid, &Users::tag >>= c__tag)))";
    const std::string aliasedJoin =
        "join<alias_a<Orders>>(on(column<cte_0>(c__uid) == alias_column<alias_a<Orders>>(&Orders::uid)))";
    const auto exists = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid FROM c NATURAL JOIN orders AS v WHERE "
                 "EXISTS (SELECT 1 FROM orders WHERE orders.uid = v.uid AND orders.oid <> v.oid);");
    REQUIRE(exists.code == prefix + "auto rows = storage.with(" + listedCte +
                               ", select(alias_column<alias_a<Orders>>(&Orders::oid), from<cte_0>(), " + aliasedJoin +
                               ", where(exists(select(1, from<Orders>(), where(c(&Orders::uid) == "
                               "alias_column<alias_a<Orders>>(&Orders::uid) and c(&Orders::oid) != "
                               "alias_column<alias_a<Orders>>(&Orders::oid)))))));");
    REQUIRE(exists.warnings == withWarnings);
    const auto scalar = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid, (SELECT count(*) FROM orders WHERE "
                 "orders.uid = v.uid) FROM c NATURAL JOIN orders AS v;");
    REQUIRE(scalar.code ==
            prefix + "auto rows = storage.with(" + listedCte +
                ", select(columns(alias_column<alias_a<Orders>>(&Orders::oid), select(count<Orders>(), "
                "from<Orders>(), where(c(&Orders::uid) == alias_column<alias_a<Orders>>(&Orders::uid)))), "
                "from<cte_0>(), " +
                aliasedJoin + "));");
    REQUIRE(scalar.warnings == withWarnings);
    const auto table = generateLastOfBatch(
        schema + "SELECT v.oid FROM users NATURAL JOIN orders AS v WHERE NOT EXISTS (SELECT 1 FROM orders WHERE "
                 "orders.name = v.name AND orders.amount > v.amount);");
    REQUIRE(table.code == "auto rows = storage.select(alias_column<alias_a<Orders>>(&Orders::oid), from<Users>(), "
                          "join<alias_a<Orders>>(on(c(&Users::name) == alias_column<alias_a<Orders>>(&Orders::name))), "
                          "where(not (exists(select(1, from<Orders>(), where(c(&Orders::name) == "
                          "alias_column<alias_a<Orders>>(&Orders::name) and c(&Orders::amount) > "
                          "alias_column<alias_a<Orders>>(&Orders::amount)))))));");
    REQUIRE(table.warnings.empty());
    const auto ownAlias = generateLastOfBatch(
        schema + "SELECT v.oid FROM users NATURAL JOIN orders AS v WHERE EXISTS (SELECT 1 FROM orders AS q WHERE "
                 "q.name = v.name AND q.oid <> v.oid);");
    REQUIRE(ownAlias.code == "auto rows = storage.select(&Orders::oid, from<Users>(), natural_join<alias_a<Orders>>(), "
                             "where(exists(select(1, from<alias_b<Orders>>(), "
                             "where(alias_column<alias_b<Orders>>(&Orders::name) == &Orders::name and "
                             "alias_column<alias_b<Orders>>(&Orders::oid) != &Orders::oid)))));");
    REQUIRE(ownAlias.warnings.empty());
}

// A `count(*)` over a FROM led by a CTE counted the table after it, `count<Orders>()`, where the FROM
// reads that table through its alias alone: sqlite_orm ran it over a FROM of `"orders"` with the CTE
// missing — `SQL logic error`. The NATURAL join a subquery reads past (card 780) is written that way,
// and a plain JOIN of the aliased table had it already. The CTE the FROM is led by is what is counted
// (runtime rows in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: count(*) over a CTE joined to an aliased table counts the CTE") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::vector<CodegenWarning> withWarnings{
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__uid = colalias_a{};\n"
                               "constexpr auto c__tag = colalias_b{};\n";
    const std::string listedCte =
        "cte<cte_0>(\"uid\", \"tag\").as(select(columns(&Users::id >>= c__uid, &Users::tag >>= c__tag)))";
    const std::string aliasedJoin =
        "join<alias_a<Orders>>(on(column<cte_0>(c__uid) == alias_column<alias_a<Orders>>(&Orders::uid)))";
    const auto natural = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT count(*) FROM c NATURAL JOIN orders AS v "
                 "WHERE EXISTS (SELECT 1 FROM orders WHERE orders.uid = v.uid AND orders.oid <> v.oid);");
    REQUIRE(natural.code == prefix + "auto rows = storage.with(" + listedCte +
                                ", select(count<cte_0>(), from<cte_0>(), " + aliasedJoin +
                                ", where(exists(select(1, from<Orders>(), where(c(&Orders::uid) == "
                                "alias_column<alias_a<Orders>>(&Orders::uid) and c(&Orders::oid) != "
                                "alias_column<alias_a<Orders>>(&Orders::oid)))))));");
    REQUIRE(natural.warnings == withWarnings);
    const auto grouped = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.uid, count(*) FROM c NATURAL JOIN orders AS "
                 "v WHERE EXISTS (SELECT 1 FROM orders WHERE orders.name = v.name AND orders.amount > v.amount) "
                 "GROUP BY v.uid ORDER BY v.uid;");
    REQUIRE(grouped.code == prefix + "auto rows = storage.with(" + listedCte +
                                ", select(columns(alias_column<alias_a<Orders>>(&Orders::uid), count<cte_0>()), "
                                "from<cte_0>(), " +
                                aliasedJoin +
                                ", where(exists(select(1, from<Orders>(), where(c(&Orders::name) == "
                                "alias_column<alias_a<Orders>>(&Orders::name) and c(&Orders::amount) > "
                                "alias_column<alias_a<Orders>>(&Orders::amount))))), "
                                "group_by(alias_column<alias_a<Orders>>(&Orders::uid)), "
                                "order_by(alias_column<alias_a<Orders>>(&Orders::uid))));");
    REQUIRE(grouped.warnings == withWarnings);
    const auto plainJoin = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT count(*) FROM c JOIN orders AS v ON v.uid = "
                 "c.uid;");
    REQUIRE(plainJoin.code ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::tag))), "
            "select(count<cte_0>(), join<alias_a<Orders>>(on(alias_column<alias_a<Orders>>(&Orders::uid) "
            "== column<cte_0>(&Users::id)))));");
    REQUIRE(plainJoin.warnings == withWarnings);
    const auto scalar = generateLastOfBatch(
        schema + "WITH c AS (SELECT id AS uid, tag FROM users) SELECT orders.oid, (SELECT count(*) FROM c NATURAL "
                 "JOIN orders AS v WHERE v.amount > orders.amount) FROM orders ORDER BY orders.oid;");
    REQUIRE(scalar.code == prefix + "auto rows = storage.with(" + listedCte +
                               ", select(columns(&Orders::oid, select(count<cte_0>(), from<cte_0>(), " + aliasedJoin +
                               ", where(alias_column<alias_a<Orders>>(&Orders::amount) > &Orders::amount))), "
                               "from<Orders>(), order_by(&Orders::oid)));");
    REQUIRE(scalar.warnings == withWarnings);
}

// Every arm of a compound body spells a bare `*` over a join out the way its driving SELECT does
// (card 649, runtime rows in codegen_tests_runtime_values.cpp): sqlite_orm reads the CTE's columns
// off the driving SELECT alone, and an arm left with `asterisk<Users>()` gave the compound three
// columns beside seven, which SQLite refused to prepare.
TEST_CASE("codegen: a bare star over a join in every arm of a compound CTE is spelled out") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    // SQLite names the second `name` column `name:1`, which the CTE declares as its column list (card 742).
    const std::string renamedPrefix = prefix + "constexpr auto c__id = colalias_a{};\n"
                                               "constexpr auto c__name = colalias_b{};\n"
                                               "constexpr auto c__tag = colalias_c{};\n"
                                               "constexpr auto c__oid = colalias_d{};\n"
                                               "constexpr auto c__uid = colalias_e{};\n"
                                               "constexpr auto c__name_1 = colalias_f{};\n"
                                               "constexpr auto c__amount = colalias_g{};\n";
    const std::string renamedCte = "cte<cte_0>(\"id\", \"name\", \"tag\", \"oid\", \"uid\", \"name:1\", \"amount\")";
    const std::string renamedOrdersColumns =
        "&Orders::oid >>= c__oid, &Orders::uid >>= c__uid, &Orders::name >>= c__name_1, &Orders::amount >>= c__amount)";
    const std::string renamedColumns =
        "select(columns(&Users::id >>= c__id, &Users::name >>= c__name, &Users::tag >>= c__tag, " +
        renamedOrdersColumns;
    const std::string renamedAliasColumns =
        "select(columns(alias_column<alias_a<Users>>(&Users::id) >>= c__id, alias_column<alias_a<Users>>(&Users::name) "
        ">>= c__name, alias_column<alias_a<Users>>(&Users::tag) >>= c__tag, " +
        renamedOrdersColumns;
    const std::string arm = "SELECT * FROM users JOIN orders ON orders.uid = users.id";
    const std::string armCode = "select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
                                "&Orders::name, &Orders::amount), join<Orders>(on(c(&Orders::uid) == &Users::id)))";
    const std::string drivingArmCode = renamedColumns + ", join<Orders>(on(c(&Orders::uid) == &Users::id)))";
    const auto unionAll =
        generateLastOfBatch(schema + "WITH c AS (" + arm + " UNION ALL " + arm + ") SELECT * FROM c;");
    REQUIRE(unionAll.code == renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(union_all(" +
                                 drivingArmCode + ", " + armCode + ")), select(asterisk<cte_0>()));");
    REQUIRE(unionAll.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto unionDistinct =
        generateLastOfBatch(schema + "WITH c AS (" + arm + " UNION " + arm + ") SELECT * FROM c;");
    REQUIRE(unionDistinct.code == renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(union_(" +
                                      drivingArmCode + ", " + armCode + ")), select(asterisk<cte_0>()));");
    REQUIRE(unionDistinct.warnings == std::vector<CodegenWarning>{{withWarning}});
    // The aliased form of card 640 failed the same way: the arm after the driving SELECT kept
    // `asterisk<Users>()`.
    const auto aliased =
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM users AS x JOIN users USING(id) UNION ALL "
                                     "SELECT * FROM users AS x JOIN users USING(id)) SELECT * FROM c;");
    const std::string aliasArmCode =
        "select(columns(alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
        "alias_column<alias_a<Users>>(&Users::tag), &Users::name, &Users::tag), join<Users>(using_(&Users::id)))";
    REQUIRE(aliased.code ==
            prefix +
                "constexpr auto c__id = colalias_a{};\n"
                "constexpr auto c__name = colalias_b{};\n"
                "constexpr auto c__tag = colalias_c{};\n"
                "constexpr auto c__name_1 = colalias_d{};\n"
                "constexpr auto c__tag_1 = colalias_e{};\n"
                "auto rows = storage.with(cte<cte_0>(\"id\", \"name\", \"tag\", \"name:1\", \"tag:1\").as(union_all("
                "select(columns(alias_column<alias_a<Users>>(&Users::id) >>= c__id, "
                "alias_column<alias_a<Users>>(&Users::name) >>= c__name, alias_column<alias_a<Users>>(&Users::tag) >>= "
                "c__tag, &Users::name >>= c__name_1, &Users::tag >>= c__tag_1), join<Users>(using_(&Users::id))), " +
                aliasArmCode + ")), select(asterisk<cte_0>()));");
    REQUIRE(aliased.warnings == std::vector<CodegenWarning>{{withWarning}});
    // An arm over a single source keeps its asterisk, as the driving SELECT does.
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (SELECT * FROM users UNION ALL SELECT * FROM users) SELECT * "
                                         "FROM c;")
                .code == prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(asterisk<Users>()), "
                                  "select(asterisk<Users>()))), select(asterisk<cte_0>()));");
}

// Where the batch does not declare the joined tables no arm can be spelled out: each keeps its
// star, and the warning is given once, at the first arm, as a compound gives every warning its arms
// share.
TEST_CASE("codegen: a bare star over a join of undeclared tables in a compound CTE is underlined") {
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string joinStarWarning = "`*` over a join in a CTE reads a source whose columns the batch does not "
                                        "declare: asterisk<T>() stands for the leading source alone, so the CTE "
                                        "leaves out the columns of the sources joined to it";
    const auto result = generateFull("WITH c AS (SELECT * FROM users JOIN orders ON orders.uid = users.id UNION ALL "
                                     "SELECT * FROM users JOIN orders ON orders.uid = users.id) SELECT * FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "auto rows = storage.with(cte<cte_0>().as(union_all(select(asterisk<Users>(), "
                           "join<Orders>(on(c(&Orders::uid) == &Users::id))), select(asterisk<Users>(), "
                           "join<Orders>(on(c(&Orders::uid) == &Users::id))))), select(asterisk<cte_0>()));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{joinStarWarning, SourceLocation{1, 12}, 56}, {withWarning}});
}

// A star over a table read by its name in the driving SELECT of a CTE is spelled out from the
// columns the batch declares wherever it is not the one result column over the leading source
// (card 660, runtime rows in codegen_tests_runtime_values.cpp): sqlite_orm counts `asterisk<T>()`
// beside other result columns as one column, and `users.*, orders.*` gave the CTE two numeric
// aliases where SQLite reads seven columns, and the CTE did not compile. `orders.*` alone over
// `FROM users JOIN orders` compiled, but the CTE named its columns by the members of `Users`.
TEST_CASE("codegen: a table star beside other columns in a CTE is spelled out") {
    const std::string schema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    // SQLite names the second `name` column `name:1`, which the CTE declares as its column list (card 742).
    const std::string renamedPrefix = prefix + "constexpr auto c__id = colalias_a{};\n"
                                               "constexpr auto c__name = colalias_b{};\n"
                                               "constexpr auto c__tag = colalias_c{};\n"
                                               "constexpr auto c__oid = colalias_d{};\n"
                                               "constexpr auto c__uid = colalias_e{};\n"
                                               "constexpr auto c__name_1 = colalias_f{};\n"
                                               "constexpr auto c__amount = colalias_g{};\n";
    const std::string renamedCte = "cte<cte_0>(\"id\", \"name\", \"tag\", \"oid\", \"uid\", \"name:1\", \"amount\")";
    const std::string renamedOrdersColumns =
        "&Orders::oid >>= c__oid, &Orders::uid >>= c__uid, &Orders::name >>= c__name_1, &Orders::amount >>= c__amount)";
    const std::string renamedColumns =
        "select(columns(&Users::id >>= c__id, &Users::name >>= c__name, &Users::tag >>= c__tag, " +
        renamedOrdersColumns;
    const std::string renamedAliasColumns =
        "select(columns(alias_column<alias_a<Users>>(&Users::id) >>= c__id, alias_column<alias_a<Users>>(&Users::name) "
        ">>= c__name, alias_column<alias_a<Users>>(&Users::tag) >>= c__tag, " +
        renamedOrdersColumns;
    const std::string onJoin = "join<Orders>(on(c(&Orders::uid) == &Users::id))";
    const auto both = generateLastOfBatch(
        schema + "WITH c AS (SELECT users.*, orders.* FROM users JOIN orders ON orders.uid = users.id) SELECT * "
                 "FROM c ORDER BY oid;");
    REQUIRE(both.code == renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(" + renamedColumns + ", " +
                             onJoin + ")), select(asterisk<cte_0>(), order_by(column<cte_0>(c__oid))));");
    REQUIRE(both.warnings == std::vector<CodegenWarning>{{withWarning}});
    const auto beside = generateLastOfBatch(
        schema + "WITH c AS (SELECT orders.oid, users.* FROM users JOIN orders ON orders.uid = users.id) SELECT * "
                 "FROM c;");
    REQUIRE(beside.code == prefix +
                               "auto rows = storage.with(cte<cte_0>().as(select(columns(&Orders::oid, &Users::id, "
                               "&Users::name, &Users::tag), " +
                               onJoin + ")), select(asterisk<cte_0>()));");
    REQUIRE(beside.warnings == std::vector<CodegenWarning>{{withWarning}});
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (SELECT users.*, 1 FROM users) SELECT * FROM c;").code ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name, "
                     "&Users::tag, 1))), select(asterisk<cte_0>()));");
    // The joined source alone is spelled out too: the CTE reads `oid` through `&Orders::oid`.
    const auto joined = generateLastOfBatch(
        schema + "WITH c AS (SELECT orders.* FROM users JOIN orders ON orders.uid = users.id) SELECT * FROM c "
                 "ORDER BY oid;");
    REQUIRE(joined.code == prefix +
                               "auto rows = storage.with(cte<cte_0>().as(select(columns(&Orders::oid, &Orders::uid, "
                               "&Orders::name, &Orders::amount), " +
                               onJoin + ")), select(asterisk<cte_0>(), order_by(column<cte_0>(&Orders::oid))));");
    // Beside the star of an aliased table, which card 640 already spelled out.
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (SELECT x.*, orders.* FROM users AS x JOIN orders ON "
                                         "orders.uid = x.id) SELECT * FROM c;")
                .code == renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(" + renamedAliasColumns +
                             ", join<Orders>(on(c(&Orders::uid) == alias_column<alias_a<Users>>(&Users::id))))), "
                             "select(asterisk<cte_0>()));");
    // Every arm of a compound body, as the driving SELECT.
    const std::string arm = "SELECT users.*, orders.* FROM users JOIN orders ON orders.uid = users.id";
    const std::string armCode = "select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
                                "&Orders::name, &Orders::amount), " +
                                onJoin + ")";
    REQUIRE(generateLastOfBatch(schema + "WITH c AS (" + arm + " UNION ALL " + arm + ") SELECT * FROM c;").code ==
            renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(union_all(" + renamedColumns + ", " +
                onJoin + "), " + armCode + ")), select(asterisk<cte_0>()));");
    // The one result column over the leading source keeps its asterisk.
    REQUIRE(generateLastOfBatch(
                schema + "WITH c AS (SELECT users.* FROM users JOIN orders ON orders.uid = users.id) SELECT * FROM c;")
                .code == prefix + "auto rows = storage.with(cte<cte_0>().as(select(asterisk<Users>(), " + onJoin +
                             ")), select(asterisk<cte_0>()));");
}

// Where the batch does not declare the table the star stays, and the warning underlines it.
TEST_CASE("codegen: a table star beside other columns in a CTE over an undeclared table is underlined") {
    const std::string withWarning = "WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                    "and `using namespace sqlite_orm::literals` scope for `_ctealias`";
    const std::string starWarning =
        ".*` in a CTE reads a table whose columns the batch does not declare: sqlite_orm counts asterisk<T>() beside "
        "other result columns as one column, and names the columns of a CTE by its leading source, so the columns "
        "have to be spelled out";
    const auto result = generateFull(
        "WITH c AS (SELECT users.*, orders.* FROM users JOIN orders ON orders.uid = users.id) SELECT * FROM c;");
    REQUIRE(result.code == "using namespace sqlite_orm::literals;\n"
                           "using cte_0 = decltype(1_ctealias);\n"
                           "auto rows = storage.with(cte<cte_0>().as(select(columns(asterisk<Users>(), "
                           "asterisk<Orders>()), join<Orders>(on(c(&Orders::uid) == &Users::id)))), "
                           "select(asterisk<cte_0>()));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{{"`users" + starWarning, SourceLocation{1, 19}, 7},
                                                           {"`orders" + starWarning, SourceLocation{1, 28}, 8},
                                                           {withWarning}});
}

// A star over the alias of a CTE in another CTE stands for the columns of that CTE, alone or beside
// other result columns. Card 645 spelled it out only beside others and left a lone star as the CTE's
// row, `asterisk<cte_0>()` (runtime cases in codegen_tests_runtime_values.cpp); where one column of the
// CTE was an unnamed expression, the star beside others was counted as one column, and alone it gave
// the later CTE no column a select could name (card 764). Now the CTE takes the names SQLite gives its
// columns as its column list, and the star stands for them.
TEST_CASE("codegen: a star over the alias of a CTE whose columns are unnamed in another CTE spells them out") {
    const std::string schema = "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, nick TEXT);\n";
    const std::vector<CodegenWarning> warnings{
        {"CTE c: column `name || 'x'` is not a C++ identifier; the column alias declared for it is named after "
         "`name_____x_`"},
        {"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using namespace "
         "sqlite_orm::literals` scope for `_ctealias`"}};
    const std::string prefix =
        "using namespace sqlite_orm::literals;\n"
        "using cte_0 = decltype(1_ctealias);\n"
        "using cte_1 = decltype(2_ctealias);\n"
        "constexpr auto c__id = colalias_a{};\n"
        "constexpr auto c__name_____x_ = colalias_b{};\n"
        "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"id\", \"name || 'x'\").as(select(columns(&Users::id "
        ">>= c__id, c(&Users::name) || \"x\" >>= c__name_____x_))), ";
    const auto joined =
        generateLastOfBatch(schema + "WITH c AS (SELECT id, name || 'x' FROM users), d AS (SELECT y.*, "
                                     "u.nick FROM c AS y JOIN users AS u ON u.id = y.id) SELECT * FROM d;");
    REQUIRE(joined.code ==
            prefix + "cte<cte_1>(std::ignore, std::ignore, &Users::nick).as(select(columns(column<cte_0>(c__id), "
                     "column<cte_0>(c__name_____x_), alias_column<alias_a<Users>>(&Users::nick)), "
                     "join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::id) == column<cte_0>(c__id)))))), "
                     "select(columns(column<cte_1>(c__id), as_optional(column<cte_1>(c__name_____x_)), "
                     "column<cte_1>(&Users::nick))));");
    REQUIRE(joined.warnings == warnings);
    const auto alone = generateLastOfBatch(
        schema + "WITH c AS (SELECT id, name || 'x' FROM users), d AS (SELECT y.* FROM c AS y) SELECT * FROM d;");
    REQUIRE(alone.code == prefix + "cte<cte_1>().as(select(columns(column<cte_0>(c__id), "
                                   "column<cte_0>(c__name_____x_))))), select(columns(column<cte_1>(c__id), "
                                   "as_optional(column<cte_1>(c__name_____x_)))));");
    REQUIRE(alone.warnings == warnings);
}

// A CTE column its driving SELECT reads off a NOT NULL column of the right side of a LEFT JOIN is
// widened where a select reads it as a result column (card 675), and nowhere else: a WHERE reads no
// row back, a COALESCE answers the NULL itself, and a column whose field holds a NULL already, or one
// of the left side, keeps its type.
TEST_CASE("codegen: a CTE column over a NOT NULL column of a LEFT JOIN is widened where it is read") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT NOT NULL); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto result =
        generateLastOfBatch(std::string(tables) + "WITH c AS (SELECT t.a, t.b, u.y FROM t LEFT JOIN u ON u.id = t.a) "
                                                  "SELECT a, b, y, coalesce(y, '-') FROM c WHERE y IS NULL;");
    REQUIRE(result.code ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(columns(&T::a, &T::b, &U::y), "
            "left_join<U>(on(c(&U::id) == &T::a)))), select(columns(column<cte_0>(&T::a), column<cte_0>(&T::b), "
            "as_optional(column<cte_0>(&U::y)), coalesce(column<cte_0>(&U::y), \"-\")), "
            "where(is_null(column<cte_0>(&U::y)))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, "
                                         "and `using namespace sqlite_orm::literals` scope for `_ctealias`"}});
}

// Such a CTE column is widened in an arm of a compound beside a string literal arm too (card 714):
// the literal went untyped, so neither arm was, and `y FROM c UNION ALL 'q'` read the NULL back as "".
TEST_CASE("codegen: a CTE column over a NOT NULL column of a LEFT JOIN is widened beside a string literal arm") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT y FROM c UNION ALL SELECT 'q';") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) == &T::a)))), "
                     "select(union_all(select(as_optional(column<cte_0>(&U::y))), select(as_optional(\"q\")))));");
    REQUIRE(lastOf("WITH c AS (SELECT u.y FROM t JOIN u ON u.id = t.a) SELECT y FROM c UNION ALL SELECT 'q';") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(&U::y, join<U>(on(c(&U::id) == &T::a)))), "
                     "select(union_all(select(column<cte_0>(&U::y)), select(\"q\"))));");
}

// A star over a CTE with a column read off a NOT NULL column of the right side of a LEFT JOIN
// read that row back as "" through `asterisk<cte_0>()` (card 715): it stands for the columns of the
// CTE, widened one by one as the columns themselves are, and so does a star over a CTE reading one.
// A CTE over an inner join keeps the star.
TEST_CASE("codegen: a star over a CTE column over a NOT NULL column of a LEFT JOIN is spelled out") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    REQUIRE(lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) == &T::a)))), "
                     "select(as_optional(column<cte_0>(&U::y))));");
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT c.* FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&T::id, &U::y), "
                     "left_join<U>(on(c(&U::id) == &T::a)))), select(columns(column<cte_0>(&T::id), "
                     "as_optional(column<cte_0>(&U::y)))));");
    REQUIRE(lastOf("WITH c AS (SELECT u.x, u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT c.*, 1 FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::x, &U::y), "
                     "left_join<U>(on(c(&U::id) == &T::a)))), select(columns(as_optional(column<cte_0>(&U::x)), "
                     "as_optional(column<cte_0>(&U::y)), 1)));");
    REQUIRE(
        lastOf("WITH c AS (SELECT u.* FROM t LEFT JOIN u ON u.id = t.a), d AS (SELECT * FROM c) SELECT * FROM d;") ==
        prefix + "using cte_1 = decltype(2_ctealias);\n"
                 "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, &U::x, &U::y), "
                 "left_join<U>(on(c(&U::id) == &T::a)))), cte<cte_1>().as(select(columns(column<cte_0>(&U::id), "
                 "column<cte_0>(&U::x), column<cte_0>(&U::y))))), select(columns(column<cte_1>(&U::id), "
                 "as_optional(column<cte_1>(&U::x)), as_optional(column<cte_1>(&U::y)))));");
    REQUIRE(lastOf("WITH c AS (SELECT u.y FROM t JOIN u ON u.id = t.a) SELECT * FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(&U::y, join<U>(on(c(&U::id) == &T::a)))), "
                     "select(asterisk<cte_0>()));");
}

// A CTE a LEFT JOIN brings in is NULL in a row with no match in every column, NOT NULL or not
// (card 731): `column<cte_0>(&U::x)` is typed by the NOT NULL field it reads and read that row back
// as 0, so the column — qualified, unqualified, under an alias or a column list, in a compound arm,
// and each column a star over the CTE stands for — is widened. A CTE over an inner join keeps its
// type.
TEST_CASE("codegen: a NOT NULL column of a CTE on the right side of a LEFT JOIN is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string cte = "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, &U::x))), ";
    const std::string join = "left_join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), order_by(&T::id)));";
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(as_optional(column<cte_0>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT x FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(as_optional(column<cte_0>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT z.x FROM t LEFT JOIN c AS z ON z.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(as_optional(column<cte_0>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(columns(column<cte_0>(&U::id), as_optional(column<cte_0>(&U::x))), " + join);
    REQUIRE(
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT t.id, c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
        prefix + cte + "select(columns(&T::id, column<cte_0>(&U::id), as_optional(column<cte_0>(&U::x))), " + join);
    REQUIRE(
        lastOf("WITH c(i, v) AS (SELECT id, y FROM u) SELECT c.v FROM t LEFT JOIN c ON c.i = t.a ORDER BY t.id;") ==
        prefix +
            "constexpr auto c__i = colalias_a{};\n"
            "constexpr auto c__v = colalias_b{};\n"
            "auto rows = storage.with(cte<cte_0>(\"i\", \"v\").as(select(columns(&U::id >>= c__i, &U::y >>= c__v))), "
            "select(as_optional(column<cte_0>(c__v)), left_join<cte_0>(on(column<cte_0>(c__i) == &T::a)), "
            "order_by(&T::id)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a UNION ALL SELECT x "
                   "FROM u;") ==
            prefix + cte +
                "select(union_all(select(as_optional(column<cte_0>(&U::x)), left_join<cte_0>(on(column<cte_0>(&U::id) "
                "== &T::a))), select(as_optional(&U::x)))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte +
                "select(column<cte_0>(&U::x), join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), "
                "order_by(&T::id)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.* FROM t JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte +
                "select(asterisk<cte_0>(), join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), "
                "order_by(&T::id)));");
}

// A compound arm over a CTE no LEFT JOIN brings in reads a column of the CTE through the field the
// body writes for it (card 739): beside an arm over the CTE on the right side of a LEFT JOIN the
// widening named no type for it and left the column as written, which read the NULL back as 0 or
// "". Every arm of the column is widened then, in either order, over an alias, a star, a column
// the body computes and a CTE over a CTE; two arms over the plain CTE keep their type.
TEST_CASE("codegen: a compound arm over a CTE beside an arm over the CTE on the right side of a LEFT JOIN is "
          "widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string cte = "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, &U::x))), ";
    const std::string join = "left_join<cte_0>(on(column<cte_0>(&U::id) == &T::a))";
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a UNION ALL SELECT x "
                   "FROM c;") == prefix + cte + "select(union_all(select(as_optional(column<cte_0>(&U::x)), " + join +
                                     "), select(as_optional(column<cte_0>(&U::x))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT x FROM c UNION ALL SELECT c.x FROM t LEFT JOIN c ON c.id "
                   "= t.a;") == prefix + cte +
                                    "select(union_all(select(as_optional(column<cte_0>(&U::x))), "
                                    "select(as_optional(column<cte_0>(&U::x)), " +
                                    join + "))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a UNION ALL SELECT * "
                   "FROM c;") == prefix + cte +
                                     "select(union_all(select(columns(column<cte_0>(&U::id), "
                                     "as_optional(column<cte_0>(&U::x))), " +
                                     join +
                                     "), select(columns(column<cte_0>(&U::id), "
                                     "as_optional(column<cte_0>(&U::x)))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, y FROM u) SELECT z.y FROM t LEFT JOIN c AS z ON z.id = t.a UNION ALL "
                   "SELECT q.y FROM c AS q;") ==
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, &U::y))), "
                "select(union_all(select(as_optional(column<cte_0>(&U::y)), " +
                join + "), select(as_optional(column<cte_0>(&U::y))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a UNION "
                   "ALL SELECT x1 FROM c;") ==
            prefix +
                "constexpr auto c__id = colalias_a{};\n"
                "constexpr auto c__x1 = colalias_b{};\n"
                "auto rows = storage.with(cte<cte_0>(\"id\", \"x1\").as(select(columns(&U::id >>= c__id, c(&U::x) "
                "+ 1 >>= c__x1))), select(union_all(select(as_optional(column<cte_0>(c__x1)), "
                "left_join<cte_0>(on(column<cte_0>(c__id) == &T::a))), select(as_optional(column<cte_0>(c__x1))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.x FROM t LEFT JOIN d ON "
                   "d.id = t.a UNION ALL SELECT x FROM d;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, &U::x))), "
            "cte<cte_1>().as(select(columns(column<cte_0>(&U::id), column<cte_0>(&U::x))))), "
            "select(union_all(select(as_optional(column<cte_1>(&U::x)), left_join<cte_1>(on(column<cte_1>(&U::id) "
            "== &T::a))), select(as_optional(column<cte_1>(&U::x))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u) SELECT x FROM c UNION ALL SELECT x FROM c;") ==
            prefix + cte + "select(union_all(select(column<cte_0>(&U::x)), select(column<cte_0>(&U::x)))));");
}

// A CTE whose driving SELECT is a star, `SELECT * FROM u` read as `asterisk<U>()`, reads the
// fields of the columns the star stands for (card 740): on the right side of a LEFT JOIN its NOT
// NULL columns read a row with no match back as 0 and "" unless widened, as they are where the
// driving SELECT names them. A nullable column and a CTE over an inner join keep their type.
TEST_CASE("codegen: a NOT NULL column of a CTE over a star on the right side of a LEFT JOIN is widened") {
    constexpr std::string_view tables =
        "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL, z TEXT); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string cte = "auto rows = storage.with(cte<cte_0>().as(select(asterisk<U>())), ";
    const std::string join = "left_join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), order_by(&T::id)));";
    REQUIRE(lastOf("WITH c AS (SELECT * FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(as_optional(column<cte_0>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT u.* FROM u) SELECT c.y FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(as_optional(column<cte_0>(&U::y)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT * FROM u) SELECT c.z FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte + "select(column<cte_0>(&U::z), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT * FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte +
                "select(columns(column<cte_0>(&U::id), as_optional(column<cte_0>(&U::x)), "
                "as_optional(column<cte_0>(&U::y)), column<cte_0>(&U::z)), " +
                join);
    REQUIRE(lastOf("WITH c AS (SELECT * FROM u) SELECT * FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte +
                "select(columns(&T::id, &T::a, column<cte_0>(&U::id), as_optional(column<cte_0>(&U::x)), "
                "as_optional(column<cte_0>(&U::y)), column<cte_0>(&U::z)), " +
                join);
    REQUIRE(lastOf("WITH c AS (SELECT * FROM u) SELECT c.x FROM t JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte +
                "select(column<cte_0>(&U::x), join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), "
                "order_by(&T::id)));");
    REQUIRE(lastOf("WITH c AS (SELECT * FROM u) SELECT c.* FROM t JOIN c ON c.id = t.a ORDER BY t.id;") ==
            prefix + cte +
                "select(asterisk<cte_0>(), join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), "
                "order_by(&T::id)));");
}

// A CTE column list names every column by `>>= c__p`, which a star in the body cannot carry:
// `c(p, q, r, s) AS (SELECT * FROM u)` kept `asterisk<U>()`, mapped no column to `c__q` and did not
// compile, and `u.*` came out as `asterisk<U>() >>= c__p` (card 748). The star is spelled out
// column by column, each named by the list, over a table, its alias, a join and an earlier CTE.
TEST_CASE("codegen: a star in the body of a CTE with a column list is spelled out") {
    constexpr std::string_view tables =
        "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL, z TEXT); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__p = colalias_a{};\n"
                               "constexpr auto c__q = colalias_b{};\n"
                               "constexpr auto c__r = colalias_c{};\n"
                               "constexpr auto c__s = colalias_d{};\n";
    const std::string cte =
        "auto rows = storage.with(cte<cte_0>(\"p\", \"q\", \"r\", \"s\").as(select(columns(&U::id >>= "
        "c__p, &U::x >>= c__q, &U::y >>= c__r, &U::z >>= c__s))), ";
    REQUIRE(lastOf("WITH c(p, q, r, s) AS (SELECT * FROM u) SELECT c.q, c.r FROM t LEFT JOIN c ON c.p = t.a;") ==
            prefix + cte +
                "select(columns(as_optional(column<cte_0>(c__q)), as_optional(column<cte_0>(c__r))), "
                "left_join<cte_0>(on(column<cte_0>(c__p) == &T::a))));");
    REQUIRE(lastOf("WITH c(p, q, r, s) AS (SELECT u.* FROM u) SELECT c.q, c.r FROM c;") ==
            prefix + cte + "select(columns(column<cte_0>(c__q), column<cte_0>(c__r))));");
    REQUIRE(lastOf("WITH c(p, q, r, s) AS (SELECT * FROM u) SELECT * FROM c;") ==
            prefix + cte + "select(asterisk<cte_0>()));");
    REQUIRE(lastOf("WITH c(p, q, r, s) AS (SELECT * FROM u WHERE x > 1) SELECT q FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"p\", \"q\", \"r\", \"s\").as(select(columns(&U::id >>= "
                     "c__p, &U::x >>= c__q, &U::y >>= c__r, &U::z >>= c__s), where(c(&U::x) > 1))), "
                     "select(column<cte_0>(c__q)));");
    REQUIRE(lastOf("WITH c(p, q, r, s) AS (SELECT * FROM u AS v) SELECT c.q FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"p\", \"q\", \"r\", \"s\").as(select(columns("
                     "alias_column<alias_a<U>>(&U::id) >>= c__p, alias_column<alias_a<U>>(&U::x) >>= c__q, "
                     "alias_column<alias_a<U>>(&U::y) >>= c__r, alias_column<alias_a<U>>(&U::z) >>= c__s))), "
                     "select(column<cte_0>(c__q)));");
}

// A column the driving SELECT of a CTE computes is typed by the expression it is generated as
// (card 738): `x + 1 AS x1` is a `double`, so on the right side of a LEFT JOIN
// `column<cte_0>(c__x1)` read a row with no match back as 0, as a column read straight off a NOT
// NULL field did; a blob, `zeroblob(2)` or `cast(x AS BLOB)`, read it back as an empty
// `std::vector<char>`. The expression is widened where it is read — qualified, unqualified, named
// by a column list, through an alias of the CTE, by a star over it and by a CTE over it — and an
// inner join or a CTE read alone keeps its type.
TEST_CASE("codegen: an expression column of a CTE on the right side of a LEFT JOIN is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto withCte = [](std::string_view column, std::string_view expression, std::string_view select) {
        const std::string name(column);
        return "using namespace sqlite_orm::literals;\n"
               "using cte_0 = decltype(1_ctealias);\n"
               "constexpr auto c__id = colalias_a{};\n"
               "constexpr auto c__" +
               name + " = colalias_b{};\n" + "auto rows = storage.with(cte<cte_0>(\"id\", \"" + name +
               "\").as(select(columns(&U::id >>= c__id, " + std::string(expression) + " >>= c__" + name + "))), " +
               std::string(select) + ");";
    };
    const std::string join = "left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), order_by(&T::id))";
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("x1", "c(&U::x) + 1", "select(as_optional(column<cte_0>(c__x1)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT x1 FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("x1", "c(&U::x) + 1", "select(as_optional(column<cte_0>(c__x1)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, upper(y) AS uy FROM u) SELECT c.uy FROM t LEFT JOIN c ON c.id = t.a "
                   "ORDER BY t.id;") ==
            withCte("uy", "upper(&U::y)", "select(as_optional(column<cte_0>(c__uy)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, x > 1 AS g FROM u) SELECT c.g FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("g", "c(&U::x) > 1", "select(as_optional(column<cte_0>(c__g)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, zeroblob(2) AS bb FROM u) SELECT c.bb FROM t LEFT JOIN c ON c.id = t.a "
                   "ORDER BY t.id;") ==
            withCte("bb", "zeroblob(2)", "select(as_optional(column<cte_0>(c__bb)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, cast(x AS BLOB) AS bb FROM u) SELECT c.bb FROM t LEFT JOIN c ON c.id = "
                   "t.a ORDER BY t.id;") ==
            withCte("bb", "cast<std::vector<char>>(&U::x)", "select(as_optional(column<cte_0>(c__bb)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, length(y) AS n FROM u) SELECT z.n FROM t LEFT JOIN c AS z ON z.id = t.a "
                   "ORDER BY t.id;") ==
            withCte("n", "length(&U::y)", "select(as_optional(column<cte_0>(c__n)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") ==
            withCte("x1",
                    "c(&U::x) + 1",
                    "select(columns(column<cte_0>(c__id), as_optional(column<cte_0>(c__x1))), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT coalesce(c.x1, -1) FROM t LEFT JOIN c ON c.id "
                   "= t.a ORDER BY t.id;") ==
            withCte("x1", "c(&U::x) + 1", "select(coalesce(column<cte_0>(c__x1), -1), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT c.x1 FROM t JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("x1",
                                       "c(&U::x) + 1",
                                       "select(column<cte_0>(c__x1), join<cte_0>(on(column<cte_0>(c__id) == &T::a)), "
                                       "order_by(&T::id))"));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT x1 FROM c ORDER BY id;") ==
            withCte("x1", "c(&U::x) + 1", "select(column<cte_0>(c__x1), order_by(column<cte_0>(c__id)))"));
    REQUIRE(lastOf("WITH c(i, v) AS (SELECT id, x * 2 FROM u) SELECT c.v FROM t LEFT JOIN c ON c.i = t.a ORDER BY "
                   "t.id;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__i = colalias_a{};\n"
            "constexpr auto c__v = colalias_b{};\n"
            "auto rows = storage.with(cte<cte_0>(\"i\", \"v\").as(select(columns(&U::id >>= c__i, c(&U::x) * 2 "
            ">>= c__v))), select(as_optional(column<cte_0>(c__v)), left_join<cte_0>(on(column<cte_0>(c__i) == "
            "&T::a)), order_by(&T::id)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u), d AS (SELECT id, x1 FROM c) SELECT d.x1 FROM t LEFT "
                   "JOIN d ON d.id = t.a ORDER BY t.id;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "constexpr auto c__id = colalias_a{};\n"
            "constexpr auto c__x1 = colalias_b{};\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"id\", \"x1\").as(select(columns(&U::id >>= "
            "c__id, c(&U::x) + 1 >>= c__x1))), cte<cte_1>().as(select(columns(column<cte_0>(c__id), "
            "column<cte_0>(c__x1))))), select(as_optional(column<cte_1>(c__x1)), "
            "left_join<cte_1>(on(column<cte_1>(c__id) == &T::a)), order_by(&T::id)));");
}

// A column the driving SELECT of a CTE computes over the right side of a LEFT JOIN of its own is
// NULL in a row with no match (card 750): `u.x + 1 AS x1` over `FROM t LEFT JOIN u` read that row
// back as 0 through the `double` it is generated as. The select reading the CTE widens it, alone
// and through a CTE over it, while an expression that answers the NULL itself — `coalesce`, `IS
// NULL` — and an inner join keep their type.
TEST_CASE("codegen: an expression column of a CTE over a LEFT JOIN of its own is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto withCte = [](std::string_view column, std::string_view expression, std::string_view select) {
        const std::string name(column);
        return "using namespace sqlite_orm::literals;\n"
               "using cte_0 = decltype(1_ctealias);\n"
               "constexpr auto c__id = colalias_a{};\n"
               "constexpr auto c__" +
               name + " = colalias_b{};\n" + "auto rows = storage.with(cte<cte_0>(\"id\", \"" + name +
               "\").as(select(columns(&T::id >>= c__id, " + std::string(expression) + " >>= c__" + name +
               "), left_join<U>(on(c(&U::id) == &T::a)))), " + std::string(select) + ");";
    };
    const std::string order = "order_by(column<cte_0>(c__id)))";
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x + 1 AS x1 FROM t LEFT JOIN u ON u.id = t.a) SELECT c.x1 FROM c ORDER "
                   "BY c.id;") == withCte("x1", "c(&U::x) + 1", "select(as_optional(column<cte_0>(c__x1)), " + order));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, upper(u.y) AS y1 FROM t LEFT JOIN u ON u.id = t.a) SELECT c.y1 FROM c "
                   "ORDER BY c.id;") ==
            withCte("y1", "upper(&U::y)", "select(as_optional(column<cte_0>(c__y1)), " + order));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x > 1 AS b FROM t LEFT JOIN u ON u.id = t.a) SELECT c.b FROM c ORDER "
                   "BY c.id;") == withCte("b", "c(&U::x) > 1", "select(as_optional(column<cte_0>(c__b)), " + order));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, length(u.y) AS n FROM t LEFT JOIN u ON u.id = t.a) SELECT c.n FROM c "
                   "ORDER BY c.id;") ==
            withCte("n", "length(&U::y)", "select(as_optional(column<cte_0>(c__n)), " + order));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, coalesce(u.x, 0) AS x1 FROM t LEFT JOIN u ON u.id = t.a) SELECT c.x1 "
                   "FROM c ORDER BY c.id;") ==
            withCte("x1", "coalesce(&U::x, 0)", "select(column<cte_0>(c__x1), " + order));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, coalesce(u.x, 0) + 1 AS x1 FROM t LEFT JOIN u ON u.id = t.a) SELECT "
                   "c.x1 FROM c ORDER BY c.id;") ==
            withCte("x1", "coalesce(&U::x, 0) + 1", "select(column<cte_0>(c__x1), " + order));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x IS NULL AS b FROM t LEFT JOIN u ON u.id = t.a) SELECT c.b FROM c "
                   "ORDER BY c.id;") == withCte("b", "is_null(&U::x)", "select(column<cte_0>(c__b), " + order));
    REQUIRE(lastOf("WITH c(i, v) AS (SELECT t.id, u.y || 'z' FROM t LEFT JOIN u ON u.id = t.a) SELECT v FROM c "
                   "ORDER BY i;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__i = colalias_a{};\n"
            "constexpr auto c__v = colalias_b{};\n"
            "auto rows = storage.with(cte<cte_0>(\"i\", \"v\").as(select(columns(&T::id >>= c__i, c(&U::y) || \"z\" "
            ">>= c__v), left_join<U>(on(c(&U::id) == &T::a)))), select(as_optional(column<cte_0>(c__v)), "
            "order_by(column<cte_0>(c__i))));");
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x + 1 AS x1 FROM t JOIN u ON u.id = t.a) SELECT c.x1 FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__id = colalias_a{};\n"
            "constexpr auto c__x1 = colalias_b{};\n"
            "auto rows = storage.with(cte<cte_0>(\"id\", \"x1\").as(select(columns(&T::id >>= c__id, c(&U::x) + 1 "
            ">>= c__x1), join<U>(on(c(&U::id) == &T::a)))), select(column<cte_0>(c__x1)));");
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x + 1 AS x1 FROM t LEFT JOIN u ON u.id = t.a), d AS (SELECT id, x1 "
                   "FROM c) SELECT d.x1 FROM d ORDER BY d.id;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "constexpr auto c__id = colalias_a{};\n"
            "constexpr auto c__x1 = colalias_b{};\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"id\", \"x1\").as(select(columns(&T::id >>= c__id, "
            "c(&U::x) + 1 >>= c__x1), left_join<U>(on(c(&U::id) == &T::a)))), "
            "cte<cte_1>().as(select(columns(column<cte_0>(c__id), column<cte_0>(c__x1))))), "
            "select(as_optional(column<cte_1>(c__x1)), order_by(column<cte_1>(c__id))));");
}

// An AND or an OR column of a CTE over the right side of a LEFT JOIN of its own, or over a column the
// schema leaves nullable, is NULL where an operand is NULL and the other one does not settle it (card
// 760): `u.x > 1 AND t.id > 0` read a row with no match back as false through the `bool` it is generated
// as. The select reading the CTE widens it whichever operand reads the NULL; `u.x IS NULL OR t.id < 0`
// answers the NULL itself and keeps its type.
TEST_CASE("codegen: an AND or an OR column of a CTE over a LEFT JOIN of its own is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto withCte = [](std::string_view expression, std::string_view from, std::string_view column) {
        return "using namespace sqlite_orm::literals;\n"
               "using cte_0 = decltype(1_ctealias);\n"
               "constexpr auto c__id = colalias_a{};\n"
               "constexpr auto c__w = colalias_b{};\n"
               "auto rows = storage.with(cte<cte_0>(\"id\", \"w\").as(select(columns(&T::id >>= c__id, " +
               std::string(expression) + " >>= c__w)" + std::string(from) + ")), select(" + std::string(column) +
               ", order_by(column<cte_0>(c__id))));";
    };
    const std::string leftJoin = ", left_join<U>(on(c(&U::id) == &T::a))";
    const std::string widened = "as_optional(column<cte_0>(c__w))";
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x > 1 AND t.id > 0 AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT c.w "
                   "FROM c ORDER BY c.id;") == withCte("c(&U::x) > 1 and c(&T::id) > 0", leftJoin, widened));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x > 1 OR t.id < 0 AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT c.w "
                   "FROM c ORDER BY c.id;") == withCte("c(&U::x) > 1 or c(&T::id) < 0", leftJoin, widened));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, t.id > 0 AND u.y = 'yy' AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT "
                   "c.w FROM c ORDER BY c.id;") == withCte("c(&T::id) > 0 and c(&U::y) == \"yy\"", leftJoin, widened));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.x IS NULL OR t.id < 0 AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT "
                   "c.w FROM c ORDER BY c.id;") ==
            withCte("is_null(&U::x) or c(&T::id) < 0", leftJoin, "column<cte_0>(c__w)"));
    REQUIRE(lastOf("WITH c AS (SELECT id, a > 1 AND id > 0 AS w FROM t) SELECT w FROM c ORDER BY id;") ==
            withCte("c(&T::a) > 1 and c(&T::id) > 0", "", widened));
}

// An expression column of a CTE with no alias is named only by its text, `x + 1`, so the CTE named no
// column list and a star over it stayed `asterisk<cte_0>()`: over a LEFT JOIN bringing the CTE in it read
// a row with no match back as `NULL, 0`, and `c."x + 1"` read a member `x___1` no struct has (card 761).
// Where a star the select spells out or the name of such a column reads the CTE, the CTE takes the names
// SQLite gives its columns as its column list; read any other way it keeps the code it had.
TEST_CASE("codegen: a CTE read through a star or by the name of an expression column with no alias names its "
          "columns") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto listed =
        [](std::string_view name, std::string_view variable, std::string_view body, std::string_view outer) {
            return "using namespace sqlite_orm::literals;\n"
                   "using cte_0 = decltype(1_ctealias);\n"
                   "constexpr auto c__id = colalias_a{};\n"
                   "constexpr auto " +
                   std::string(variable) + " = colalias_b{};\n" + "auto rows = storage.with(cte<cte_0>(\"id\", \"" +
                   std::string(name) + "\").as(select(" + std::string(body) + ")), select(" + std::string(outer) +
                   "));";
        };
    const std::string xPlusOne = "columns(&U::id >>= c__id, c(&U::x) + 1 >>= c__x___1)";
    const std::string leftJoin = ", left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), order_by(&T::id)";
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            listed("x + 1",
                   "c__x___1",
                   xPlusOne,
                   "columns(column<cte_0>(c__id), as_optional(column<cte_0>(c__x___1)))" + leftJoin));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT * FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            listed("x + 1",
                   "c__x___1",
                   xPlusOne,
                   "columns(&T::id, &T::a, column<cte_0>(c__id), as_optional(column<cte_0>(c__x___1)))" + leftJoin));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.\"x + 1\" FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") ==
            listed("x + 1", "c__x___1", xPlusOne, "as_optional(column<cte_0>(c__x___1))" + leftJoin));
    REQUIRE(lastOf("WITH c AS (SELECT id, upper(y) FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") ==
            listed("upper(y)",
                   "c__upper_y_",
                   "columns(&U::id >>= c__id, upper(&U::y) >>= c__upper_y_)",
                   "columns(column<cte_0>(c__id), as_optional(column<cte_0>(c__upper_y_)))" + leftJoin));
    REQUIRE(lastOf("WITH c AS (SELECT t.id, u.y || 'z' FROM t LEFT JOIN u ON u.id = t.a) SELECT c.* FROM c ORDER BY "
                   "c.id;") ==
            listed("u.y || 'z'",
                   "c__u_y_____z_",
                   "columns(&T::id >>= c__id, c(&U::y) || \"z\" >>= c__u_y_____z_), left_join<U>(on(c(&U::id) == "
                   "&T::a))",
                   "columns(column<cte_0>(c__id), as_optional(column<cte_0>(c__u_y_____z_))), "
                   "order_by(column<cte_0>(c__id))"));
    // By the name of such a column in any clause, in a subquery, or in the body of a later CTE.
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.id FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "c.\"x + 1\", t.id;") ==
            listed("x + 1",
                   "c__x___1",
                   xPlusOne,
                   "column<cte_0>(c__id), left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), "
                   "multi_order_by(order_by(column<cte_0>(c__x___1)), order_by(&T::id))"));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT t.id FROM t LEFT JOIN c ON c.id = t.a WHERE c.\"x + "
                   "1\" IS NULL ORDER BY t.id;") ==
            listed("x + 1",
                   "c__x___1",
                   xPlusOne,
                   "&T::id, left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), "
                   "where(is_null(column<cte_0>(c__x___1))), order_by(&T::id)"));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT t.id, (SELECT c.\"x + 1\" FROM c WHERE c.id = t.a) "
                   "FROM t ORDER BY t.id;") ==
            listed("x + 1",
                   "c__x___1",
                   xPlusOne,
                   "columns(&T::id, as_optional(select(column<cte_0>(c__x___1), from<cte_0>(), "
                   "where(column<cte_0>(c__id) == &T::a)))), from<T>(), order_by(&T::id)"));
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT id, \"x + 1\" FROM c) SELECT d.* FROM t LEFT "
                   "JOIN d ON d.id = t.a ORDER BY t.id;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "constexpr auto c__id = colalias_a{};\n"
            "constexpr auto c__x___1 = colalias_b{};\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"id\", \"x + 1\").as(select(" +
                xPlusOne +
                ")), cte<cte_1>().as(select(columns(column<cte_0>(c__id), column<cte_0>(c__x___1))))), "
                "select(columns(column<cte_1>(c__id), as_optional(column<cte_1>(c__x___1))), "
                "left_join<cte_1>(on(column<cte_1>(c__id) == &T::a)), order_by(&T::id)));");
    const std::string unlisted = "using namespace sqlite_orm::literals;\n"
                                 "using cte_0 = decltype(1_ctealias);\n"
                                 "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, c(&U::x) + 1))), ";
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.* FROM c ORDER BY c.id;") ==
            unlisted + "select(asterisk<cte_0>(), order_by(column<cte_0>(&U::id))));");
    REQUIRE(
        lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.id FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
        unlisted +
            "select(column<cte_0>(&U::id), left_join<cte_0>(on(column<cte_0>(&U::id) == &T::a)), order_by(&T::id)));");
}

// The same column read by name in a DML statement under WITH - in SET or WHERE of an UPDATE or a DELETE,
// in the SELECT or VALUES of an INSERT - gave the CTE no column list, so the statement read a member
// `&U::x___1` no struct has and did not compile (card 768). It reads the column alias now; a DML statement
// reading the CTE some other way keeps the code it had.
TEST_CASE("codegen: a CTE read by the name of an expression column with no alias in a DML statement names its "
          "columns") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string listed = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__id = colalias_a{};\n"
                               "constexpr auto c__x___1 = colalias_b{};\n"
                               "storage.with(cte<cte_0>(\"id\", \"x + 1\").as(select(columns(&U::id >>= c__id, "
                               "c(&U::x) + 1 >>= c__x___1))), ";
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) UPDATE t SET a = (SELECT c.\"x + 1\" FROM c WHERE c.id = "
                   "t.id) WHERE id = 7;") ==
            listed + "update_all(set(c(&T::a) = select(column<cte_0>(c__x___1), from<cte_0>(), "
                     "where(column<cte_0>(c__id) == &T::id))), where(c(&T::id) == 7)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) DELETE FROM t WHERE a IN (SELECT \"x + 1\" FROM c);") ==
            listed + "remove_all<T>(where(in(&T::a, select(column<cte_0>(c__x___1))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) INSERT INTO t (id, a) SELECT id + 100, \"x + 1\" FROM c;") ==
            listed + "insert(into<T>(), columns(&T::id, &T::a), select(columns(column<cte_0>(c__id) + 100, "
                     "column<cte_0>(c__x___1)))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) INSERT INTO t (id, a) VALUES (5, (SELECT c.\"x + 1\" FROM c "
                   "WHERE c.id = 7));") ==
            listed + "insert(into<T>(), columns(&T::id, &T::a), values(std::make_tuple(5, "
                     "select(column<cte_0>(c__x___1), where(column<cte_0>(c__id) == 7))))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x + 1 FROM u) DELETE FROM t WHERE id IN (SELECT id FROM c);") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "storage.with(cte<cte_0>().as(select(columns(&U::id, c(&U::x) + 1))), "
            "remove_all<T>(where(in(&T::id, select(column<cte_0>(&U::id))))));");
}

// The column list a star or a name reading such a column gives the CTE names the column after `x___1`, which
// the warning says, and a bare `*` over a join reading the CTE spells out its columns, so the warning that the
// batch does not declare them is gone. A CTE read any other way gives no column list and no warning of it.
TEST_CASE("codegen: a CTE read through a star or by the name of an expression column with no alias warns of the "
          "name of its column") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto warningsOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).warnings;
    };
    const CodegenWarning with{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                              "namespace sqlite_orm::literals` scope for `_ctealias`"};
    const std::vector<CodegenWarning> named{
        {"CTE c: column `x + 1` is not a C++ identifier; the column alias declared for it is named after `x___1`"},
        with};
    REQUIRE(warningsOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                       "t.id;") == named);
    REQUIRE(warningsOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT * FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                       "t.id;") == named);
    REQUIRE(warningsOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT * FROM t LEFT JOIN c USING(id) ORDER BY t.id;") ==
            named);
    REQUIRE(warningsOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.\"x + 1\" FROM t LEFT JOIN c ON c.id = t.a "
                       "ORDER BY t.id;") == named);
    REQUIRE(warningsOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT t.id FROM t LEFT JOIN c ON c.id = t.a WHERE "
                       "c.\"x + 1\" IS NULL ORDER BY t.id;") == named);
    REQUIRE(warningsOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.* FROM c ORDER BY c.id;") ==
            std::vector<CodegenWarning>{with});
}

// Two expression columns of one text, `x + 1, x + 1`, gave the CTE a column list repeating a name, so it
// was named none and `c.*` over a LEFT JOIN read a row with no match back as `NULL, 0, 0` (card 765).
// SQLite names the second `x + 1:1`, a name the case of its own text keeps, and so does the list. A name
// so made is not warned of, as `id:1` of two `id` columns is not.
TEST_CASE("codegen: a CTE repeating the text of an expression column with no alias names the repeat as SQLite "
          "does") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto generated = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql));
    };
    const auto listed =
        [](std::string_view names, std::string_view variables, std::string_view body, std::string_view outer) {
            return "using namespace sqlite_orm::literals;\n"
                   "using cte_0 = decltype(1_ctealias);\n" +
                   std::string(variables) + "auto rows = storage.with(cte<cte_0>(" + std::string(names) +
                   ").as(select(" + std::string(body) + ")), select(" + std::string(outer) + "));";
        };
    const std::string variables = "constexpr auto c__id = colalias_a{};\n"
                                  "constexpr auto c__x___1 = colalias_b{};\n"
                                  "constexpr auto c__x___1_1 = colalias_c{};\n";
    const std::string body = "columns(&U::id >>= c__id, c(&U::x) + 1 >>= c__x___1, c(&U::x) + 1 >>= c__x___1_1)";
    const std::string leftJoin = ", left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), order_by(&T::id)";
    const CodegenWarning with{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                              "namespace sqlite_orm::literals` scope for `_ctealias`"};
    const CodegenWarning xPlusOne{
        "CTE c: column `x + 1` is not a C++ identifier; the column alias declared for it is named after `x___1`"};
    const auto star =
        generated("WITH c AS (SELECT id, x + 1, x + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                  "t.id;");
    REQUIRE(star.code == listed("\"id\", \"x + 1\", \"x + 1:1\"",
                                variables,
                                body,
                                "columns(column<cte_0>(c__id), as_optional(column<cte_0>(c__x___1)), "
                                "as_optional(column<cte_0>(c__x___1_1)))" +
                                    leftJoin));
    REQUIRE(star.warnings == std::vector<CodegenWarning>{xPlusOne, with});
    REQUIRE(generated("WITH c AS (SELECT id, x + 1, X + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER "
                      "BY t.id;")
                .code == listed("\"id\", \"x + 1\", \"X + 1:1\"",
                                "constexpr auto c__id = colalias_a{};\n"
                                "constexpr auto c__x___1 = colalias_b{};\n"
                                "constexpr auto c__X___1_1 = colalias_c{};\n",
                                "columns(&U::id >>= c__id, c(&U::x) + 1 >>= c__x___1, c(&U::x) + 1 >>= c__X___1_1)",
                                "columns(column<cte_0>(c__id), as_optional(column<cte_0>(c__x___1)), "
                                "as_optional(column<cte_0>(c__X___1_1)))" +
                                    leftJoin));
    REQUIRE(
        generated("WITH c AS (SELECT id, x + 1, x + 1 FROM u) SELECT c.\"x + 1:1\" FROM t LEFT JOIN c ON c.id = "
                  "t.a ORDER BY t.id;")
            .code ==
        listed("\"id\", \"x + 1\", \"x + 1:1\"", variables, body, "as_optional(column<cte_0>(c__x___1_1))" + leftJoin));
    const auto twoIds =
        generated("WITH c AS (SELECT id, id, x + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                  "t.id;");
    REQUIRE(twoIds.code == listed("\"id\", \"id:1\", \"x + 1\"",
                                  "constexpr auto c__id = colalias_a{};\n"
                                  "constexpr auto c__id_1 = colalias_b{};\n"
                                  "constexpr auto c__x___1 = colalias_c{};\n",
                                  "columns(&U::id >>= c__id, &U::id >>= c__id_1, c(&U::x) + 1 >>= c__x___1)",
                                  "columns(column<cte_0>(c__id), column<cte_0>(c__id_1), "
                                  "as_optional(column<cte_0>(c__x___1)))" +
                                      leftJoin));
    REQUIRE(twoIds.warnings == std::vector<CodegenWarning>{xPlusOne, with});
    // Read through a star sqlite_orm reads whole, the CTE keeps the code it had.
    const auto alone = generated("WITH c AS (SELECT id, x + 1, x + 1 FROM u) SELECT c.* FROM c ORDER BY c.id;");
    REQUIRE(alone.code == "using namespace sqlite_orm::literals;\n"
                          "using cte_0 = decltype(1_ctealias);\n"
                          "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, c(&U::x) + 1, c(&U::x) + "
                          "1))), select(asterisk<cte_0>(), order_by(column<cte_0>(&U::id))));");
    REQUIRE(alone.warnings == std::vector<CodegenWarning>{with});
}

// A CTE reading an earlier one through a star, `d AS (SELECT * FROM c)`, was `asterisk<cte_0>()`, which
// gives `d` no column a select reading it can name: `column<cte_1>("id")` did not compile, whatever `c`
// read (card 764). The star stands for the columns the batch names `c`, and a `c` with an expression column
// of no alias takes the names SQLite gives its columns as its column list for it.
TEST_CASE("codegen: a star over an earlier CTE in a CTE body stands for its columns") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto generated = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql));
    };
    const std::string listed = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "using cte_1 = decltype(2_ctealias);\n"
                               "constexpr auto c__id = colalias_a{};\n"
                               "constexpr auto c__x___1 = colalias_b{};\n"
                               "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"id\", \"x + 1\").as(select("
                               "columns(&U::id >>= c__id, c(&U::x) + 1 >>= c__x___1))), cte<cte_1>().as(select("
                               "columns(column<cte_0>(c__id), column<cte_0>(c__x___1))))), select(";
    const std::string leftJoin = ", left_join<cte_1>(on(column<cte_1>(c__id) == &T::a)), order_by(&T::id)));";
    const CodegenWarning with{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                              "namespace sqlite_orm::literals` scope for `_ctealias`"};
    const CodegenWarning xPlusOne{
        "CTE c: column `x + 1` is not a C++ identifier; the column alias declared for it is named after `x___1`"};
    const auto star = generated("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c) SELECT d.* FROM t LEFT "
                                "JOIN d ON d.id = t.a ORDER BY t.id;");
    REQUIRE(star.code == listed + "columns(column<cte_1>(c__id), as_optional(column<cte_1>(c__x___1)))" + leftJoin);
    REQUIRE(star.warnings == std::vector<CodegenWarning>{xPlusOne, with});
    REQUIRE(generated("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT c.* FROM c) SELECT d.* FROM t LEFT JOIN d "
                      "ON d.id = t.a ORDER BY t.id;")
                .code == listed + "columns(column<cte_1>(c__id), as_optional(column<cte_1>(c__x___1)))" + leftJoin);
    REQUIRE(generated("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c) SELECT d.\"x + 1\" FROM t LEFT "
                      "JOIN d ON d.id = t.a ORDER BY t.id;")
                .code == listed + "as_optional(column<cte_1>(c__x___1))" + leftJoin);
    REQUIRE(generated("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c) SELECT * FROM d;").code ==
            listed + "asterisk<cte_1>()));");
    REQUIRE(generated("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c), e AS (SELECT * FROM d) SELECT "
                      "e.* FROM t LEFT JOIN e ON e.id = t.a ORDER BY t.id;")
                .code == "using namespace sqlite_orm::literals;\n"
                         "using cte_0 = decltype(1_ctealias);\n"
                         "using cte_1 = decltype(2_ctealias);\n"
                         "using cte_2 = decltype(3_ctealias);\n"
                         "constexpr auto c__id = colalias_a{};\n"
                         "constexpr auto c__x___1 = colalias_b{};\n"
                         "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"id\", \"x + 1\").as(select("
                         "columns(&U::id >>= c__id, c(&U::x) + 1 >>= c__x___1))), cte<cte_1>().as(select("
                         "columns(column<cte_0>(c__id), column<cte_0>(c__x___1)))), cte<cte_2>().as(select("
                         "columns(column<cte_1>(c__id), column<cte_1>(c__x___1))))), select(columns("
                         "column<cte_2>(c__id), as_optional(column<cte_2>(c__x___1))), left_join<cte_2>(on("
                         "column<cte_2>(c__id) == &T::a)), order_by(&T::id)));");
    // An earlier CTE naming every column already is spelled out by the members it reads.
    const auto named = generated("WITH c AS (SELECT id, x FROM u), d AS (SELECT * FROM c) SELECT d.* FROM t LEFT JOIN "
                                 "d ON d.id = t.a ORDER BY t.id;");
    REQUIRE(named.code == "using namespace sqlite_orm::literals;\n"
                          "using cte_0 = decltype(1_ctealias);\n"
                          "using cte_1 = decltype(2_ctealias);\n"
                          "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, "
                          "&U::x))), cte<cte_1>().as(select(columns(column<cte_0>(&U::id), column<cte_0>(&U::x))))), "
                          "select(columns(column<cte_1>(&U::id), as_optional(column<cte_1>(&U::x))), "
                          "left_join<cte_1>(on(column<cte_1>(&U::id) == &T::a)), order_by(&T::id)));");
    REQUIRE(named.warnings == std::vector<CodegenWarning>{with});
    REQUIRE(generated("WITH c AS (SELECT * FROM t), d AS (SELECT * FROM c) SELECT d.a FROM d ORDER BY d.id;").code ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(asterisk<T>())), "
            "cte<cte_1>().as(select(columns(column<cte_0>(&T::id), column<cte_0>(&T::a))))), "
            "select(column<cte_1>(&T::a), order_by(column<cte_1>(&T::id))));");
}

// A COALESCE or an IFNULL sqlite_orm reduces to a type holding no NULL is typed that type (card
// 750): `coalesce(x, 0) AS x1` over a NOT NULL INTEGER is an `int64_t`, so on the right side of a
// LEFT JOIN `column<cte_0>(c__x1)` read a row with no match back as 0. Read alone it keeps its type.
TEST_CASE("codegen: a coalesce column of a CTE on the right side of a LEFT JOIN is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto withCte = [](std::string_view expression, std::string_view select) {
        return "using namespace sqlite_orm::literals;\n"
               "using cte_0 = decltype(1_ctealias);\n"
               "constexpr auto c__id = colalias_a{};\n"
               "constexpr auto c__x1 = colalias_b{};\n"
               "auto rows = storage.with(cte<cte_0>(\"id\", \"x1\").as(select(columns(&U::id >>= c__id, " +
               std::string(expression) + " >>= c__x1))), " + std::string(select) + ");";
    };
    const std::string join = "left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), order_by(&T::id))";
    REQUIRE(lastOf("WITH c AS (SELECT id, coalesce(x, 0) AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = "
                   "t.a ORDER BY t.id;") ==
            withCte("coalesce(&U::x, 0)", "select(as_optional(column<cte_0>(c__x1)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, ifnull(x, 2) AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a "
                   "ORDER BY t.id;") ==
            withCte("ifnull(&U::x, 2)", "select(as_optional(column<cte_0>(c__x1)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, coalesce(x, 0) AS x1 FROM u) SELECT c.x1 FROM c;") ==
            withCte("coalesce(&U::x, 0)", "select(column<cte_0>(c__x1))"));
}

// A column the driving SELECT of a CTE computes over a column the schema leaves nullable is NULL
// where that column is (card 754): `a > 1 AS v` read a NULL `a` back as 0 through the `bool` it is
// generated as. The select reading the CTE widens it, alone and through a CTE over it, while an
// expression that answers the NULL itself — `coalesce`, `IS NULL` — and one over the rowid alias
// keep their type.
TEST_CASE("codegen: an expression column of a CTE over a nullable column is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto withCte = [](std::string_view expression, std::string_view select) {
        return "using namespace sqlite_orm::literals;\n"
               "using cte_0 = decltype(1_ctealias);\n"
               "constexpr auto c__v = colalias_a{};\n"
               "auto rows = storage.with(cte<cte_0>(\"v\").as(select(" +
               std::string(expression) + " >>= c__v)), " + std::string(select) + ");";
    };
    const std::string widened = "select(as_optional(column<cte_0>(c__v)))";
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t) SELECT v FROM c;") == withCte("c(&T::a) > 1", widened));
    REQUIRE(lastOf("WITH c AS (SELECT a + 1 AS v FROM t) SELECT v FROM c;") == withCte("c(&T::a) + 1", widened));
    REQUIRE(lastOf("WITH c(v) AS (SELECT a + 1 FROM t) SELECT v FROM c;") == withCte("c(&T::a) + 1", widened));
    REQUIRE(lastOf("WITH c AS (SELECT b || 'x' AS v FROM t) SELECT c.v FROM c;") ==
            withCte("c(&T::b) || \"x\"", widened));
    REQUIRE(lastOf("WITH c AS (SELECT upper(b) AS v FROM t) SELECT v FROM c;") == withCte("upper(&T::b)", widened));
    REQUIRE(lastOf("WITH c AS (SELECT -a AS v FROM t) SELECT v FROM c;") == withCte("(c(0) - c(&T::a))", widened));
    REQUIRE(lastOf("WITH c AS (SELECT id + 1 AS v FROM t) SELECT v FROM c;") ==
            withCte("c(&T::id) + 1", "select(column<cte_0>(c__v))"));
    REQUIRE(lastOf("WITH c AS (SELECT a IS NULL AS v FROM t) SELECT v FROM c;") ==
            withCte("is_null(&T::a)", "select(column<cte_0>(c__v))"));
    REQUIRE(lastOf("WITH c AS (SELECT coalesce(a, 0) + 1 AS v FROM t) SELECT v FROM c;") ==
            withCte("coalesce(&T::a, 0) + 1", "select(column<cte_0>(c__v))"));
    REQUIRE(lastOf("WITH c AS (SELECT a + 1 AS x FROM t), d AS (SELECT x * 2 AS w FROM c) SELECT w FROM d;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "constexpr auto c__x = colalias_a{};\n"
            "constexpr auto d__w = colalias_b{};\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"x\").as(select(c(&T::a) + 1 >>= c__x)), "
            "cte<cte_1>(\"w\").as(select(column<cte_0>(c__x) * 2 >>= d__w))), "
            "select(as_optional(column<cte_1>(d__w))));");
}

// A literal and a CASE column of a CTE are typed by the code they are generated as (card 751): `1
// AS one` is the `int` constant, `'q' AS s` the `std::string` sqlite_orm reads it back as, and a CASE
// the `R` of its `case_<R>`, so a LEFT JOIN bringing the CTE in widens them with `as_optional`; a
// row with no match read back as 0 or "" before. The literal column of a recursive CTE is typed by
// its driving arm. Read alone they keep their type.
TEST_CASE("codegen: a literal or a CASE column of a CTE on the right side of a LEFT JOIN is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const auto withCte = [](std::string_view column, std::string_view expression, std::string_view select) {
        const std::string name(column);
        return "using namespace sqlite_orm::literals;\n"
               "using cte_0 = decltype(1_ctealias);\n"
               "constexpr auto c__id = colalias_a{};\n"
               "constexpr auto c__" +
               name + " = colalias_b{};\n" + "auto rows = storage.with(cte<cte_0>(\"id\", \"" + name +
               "\").as(select(columns(&U::id >>= c__id, " + std::string(expression) + " >>= c__" + name + "))), " +
               std::string(select) + ");";
    };
    const std::string join = "left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), order_by(&T::id))";
    REQUIRE(lastOf("WITH c AS (SELECT id, 1 AS one FROM u) SELECT c.one FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("one", "1", "select(as_optional(column<cte_0>(c__one)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, 'q' AS s FROM u) SELECT c.s FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("s", "\"q\"", "select(as_optional(column<cte_0>(c__s)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, 2.5 AS r FROM u) SELECT c.r FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("r", "2.5", "select(as_optional(column<cte_0>(c__r)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, CASE WHEN x > 1 THEN 'a' ELSE 'b' END AS k FROM u) SELECT c.k FROM t LEFT "
                   "JOIN c ON c.id = t.a ORDER BY t.id;") ==
            withCte("k",
                    "case_<std::string>().when(c(&U::x) > 1, then(\"a\")).else_(\"b\").end()",
                    "select(as_optional(column<cte_0>(c__k)), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, NULL AS n FROM u) SELECT c.n FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
                   "t.id;") == withCte("n", "nullptr", "select(column<cte_0>(c__n), " + join));
    REQUIRE(lastOf("WITH c AS (SELECT id, 1 AS one FROM u) SELECT c.one FROM c ORDER BY c.id;") ==
            withCte("one", "1", "select(column<cte_0>(c__one), order_by(column<cte_0>(c__id)))"));
    REQUIRE(lastOf("WITH RECURSIVE c(id, n) AS (SELECT 7, 1 UNION ALL SELECT id + 1, n + 1 FROM c WHERE n < 2) "
                   "SELECT c.n FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__id = colalias_a{};\n"
            "constexpr auto c__n = colalias_b{};\n"
            "auto rows = storage.with_recursive(cte<cte_0>(\"id\", \"n\").as(union_all(select(columns(7 >>= c__id, 1 "
            ">>= c__n)), select(columns(column<cte_0>(c__id) + 1, column<cte_0>(c__n) + 1), where(column<cte_0>(c__n) "
            "< 2)))), select(as_optional(column<cte_0>(c__n)), left_join<cte_0>(on(column<cte_0>(c__id) == &T::a)), "
            "order_by(&T::id)));");
}

// A CTE reading a column of an earlier CTE reads the field that one does (card 731): `d.x` over
// `d AS (SELECT id, x FROM c)` on the right side of a LEFT JOIN read a row with no match back as 0
// through `column<cte_1>(&U::x)` — whether `d` names `c`'s column qualified, unqualified or through
// an alias, a CTE further down reading `d` alike, and each column a star over `d` stands for.
TEST_CASE("codegen: a NOT NULL column of a CTE over a CTE on the right side of a LEFT JOIN is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "using cte_1 = decltype(2_ctealias);\n";
    const std::string ctes =
        "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, &U::x))), "
        "cte<cte_1>().as(select(columns(column<cte_0>(&U::id), column<cte_0>(&U::x))))), ";
    const std::string join = "left_join<cte_1>(on(column<cte_1>(&U::id) == &T::a)), order_by(&T::id)));";
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.x FROM t LEFT JOIN d ON "
                   "d.id = t.a ORDER BY t.id;") == prefix + ctes + "select(as_optional(column<cte_1>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT c.id, c.x FROM c) SELECT d.x FROM t LEFT JOIN d ON "
                   "d.id = t.a ORDER BY t.id;") == prefix + ctes + "select(as_optional(column<cte_1>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT z.id, z.x FROM c z) SELECT d.x FROM t LEFT JOIN d "
                   "ON d.id = t.a ORDER BY t.id;") ==
            prefix + ctes + "select(as_optional(column<cte_1>(&U::x)), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.* FROM t LEFT JOIN d ON "
                   "d.id = t.a ORDER BY t.id;") ==
            prefix + ctes + "select(columns(column<cte_1>(&U::id), as_optional(column<cte_1>(&U::x))), " + join);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c), e AS (SELECT id, x FROM d) SELECT "
                   "e.x FROM t LEFT JOIN e ON e.id = t.a ORDER BY t.id;") ==
            prefix + "using cte_2 = decltype(3_ctealias);\n" +
                "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, &U::x))), "
                "cte<cte_1>().as(select(columns(column<cte_0>(&U::id), column<cte_0>(&U::x)))), "
                "cte<cte_2>().as(select(columns(column<cte_1>(&U::id), column<cte_1>(&U::x))))), "
                "select(as_optional(column<cte_2>(&U::x)), left_join<cte_2>(on(column<cte_2>(&U::id) == &T::a)), "
                "order_by(&T::id)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.x FROM t JOIN d ON d.id = "
                   "t.a ORDER BY t.id;") ==
            prefix + ctes +
                "select(column<cte_1>(&U::x), join<cte_1>(on(column<cte_1>(&U::id) == &T::a)), order_by(&T::id)));");
}

// A CTE reading `t.id` and `c.id` carries the columns `id` and `id:1`, as SQLite renames the second
// (card 742): its names did not say every column, so a star over it stayed `asterisk<cte_1>()` and
// read a row with no match of the LEFT JOIN in its body back as 0 through the NOT NULL `&U::x`, and
// the field of `c.id` was noted as the one of `id`. The CTE declares the renamed names as its column
// list — sqlite_orm finds `column<cte_1>(&U::id)` by the name `id` the member maps, the first column
// — and a star over it, written out or written `t.*, c.*` or `*` in its body, reads each column; a
// CTE over it alike. An inner join keeps the star.
TEST_CASE("codegen: a NOT NULL column of a CTE repeating a column name beside a LEFT JOIN is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "using cte_1 = decltype(2_ctealias);\n";
    const std::string fourColumns =
        prefix +
        "constexpr auto d__id = colalias_a{};\n"
        "constexpr auto d__a = colalias_b{};\n"
        "constexpr auto d__id_1 = colalias_c{};\n"
        "constexpr auto d__x = colalias_d{};\n"
        "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, &U::x))), "
        "cte<cte_1>(\"id\", \"a\", \"id:1\", \"x\").as(select(columns(&T::id >>= d__id, &T::a >>= d__a, "
        "column<cte_0>(&U::id) >>= d__id_1, column<cte_0>(&U::x) >>= d__x), left_join<cte_0>(on(column<cte_0>(&U::id) "
        "== &T::a))))), select(columns(column<cte_1>(d__id), column<cte_1>(d__a), column<cte_1>(d__id_1), "
        "as_optional(column<cte_1>(d__x)))));";
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.id, t.a, c.id, c.x FROM t LEFT JOIN c ON c.id = "
                   "t.a) SELECT * FROM d;") == fourColumns);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.*, c.* FROM t LEFT JOIN c ON c.id = t.a) SELECT * "
                   "FROM d;") == fourColumns);
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT * FROM t LEFT JOIN c ON c.id = t.a) SELECT * FROM "
                   "d;") == fourColumns);
    const std::string threeColumns = "constexpr auto d__id = colalias_a{};\n"
                                     "constexpr auto d__id_1 = colalias_b{};\n"
                                     "constexpr auto d__x = colalias_c{};\n";
    const std::string ctes = "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&U::id, "
                             "&U::x))), cte<cte_1>(\"id\", \"id:1\", \"x\").as(select(columns(&T::id >>= d__id, "
                             "column<cte_0>(&U::id) >>= d__id_1, column<cte_0>(&U::x) >>= d__x), ";
    const std::string leftJoin = "left_join<cte_0>(on(column<cte_0>(&U::id) == &T::a))))";
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.id, c.id, c.x FROM t LEFT JOIN c ON c.id = t.a) "
                   "SELECT id FROM d;") ==
            prefix + threeColumns + ctes + leftJoin + "), select(column<cte_1>(d__id)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.id, c.id, c.x FROM t LEFT JOIN c ON c.id = t.a) "
                   "SELECT \"id:1\" FROM d;") ==
            prefix + threeColumns + ctes + leftJoin + "), select(column<cte_1>(d__id_1)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.id, c.id, c.x FROM t LEFT JOIN c ON c.id = t.a), "
                   "e AS (SELECT * FROM d) SELECT * FROM e;") ==
            prefix + "using cte_2 = decltype(3_ctealias);\n" + threeColumns + ctes + leftJoin +
                ", cte<cte_2>().as(select(columns(column<cte_1>(d__id), column<cte_1>(d__id_1), "
                "column<cte_1>(d__x))))), select(columns(column<cte_2>(d__id), column<cte_2>(d__id_1), "
                "as_optional(column<cte_2>(d__x)))));");
    REQUIRE(lastOf("WITH d AS (SELECT t.id, u.id, u.x FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n" +
                threeColumns +
                "auto rows = storage.with(cte<cte_0>(\"id\", \"id:1\", \"x\").as(select(columns(&T::id >>= d__id, "
                "&U::id >>= d__id_1, &U::x >>= d__x), left_join<U>(on(c(&U::id) == &T::a)))), "
                "select(columns(column<cte_0>(d__id), column<cte_0>(d__id_1), as_optional(column<cte_0>(d__x)))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.id, c.id, c.x FROM t JOIN c ON c.id = t.a) SELECT "
                   "* FROM d;") ==
            prefix + threeColumns + ctes +
                "join<cte_0>(on(column<cte_0>(&U::id) == &T::a))))), select(asterisk<cte_1>()));");
}

// sqlite_orm types a column of a compound CTE by the field of its first arm, so `x` of
// `c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t)` read the NULL of the nullable `t.a` back
// as 0 through `column<cte_0>(&U::x)` (card 743). Such a column is widened where it is read — a later
// arm reading a nullable column, a NOT NULL one a LEFT JOIN of that arm null-extends, or a nullable
// column of an earlier CTE —, and a later arm reading the rowid alias or a NOT NULL column leaves it
// as it is.
TEST_CASE("codegen: a NOT NULL column of a compound CTE a later arm reads a NULL into is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string cte = "auto rows = storage.with(cte<cte_0>().as(union_all(select(columns(&U::id, &U::x)), "
                            "select(columns(&T::id, &T::a)))), ";
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT c.id, c.x, t.id, t.a, t.b "
                   "FROM c JOIN t ON t.id = c.id ORDER BY c.id;") ==
            prefix + cte +
                "select(columns(column<cte_0>(&U::id), as_optional(column<cte_0>(&U::x)), &T::id, &T::a, &T::b), "
                "join<T>(on(c(&T::id) == column<cte_0>(&U::id))), order_by(column<cte_0>(&U::id))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT x FROM c ORDER BY id;") ==
            prefix + cte + "select(as_optional(column<cte_0>(&U::x)), order_by(column<cte_0>(&U::id))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT * FROM c ORDER BY id;") ==
            prefix + cte +
                "select(columns(column<cte_0>(&U::id), as_optional(column<cte_0>(&U::x))), "
                "order_by(column<cte_0>(&U::id))));");
    REQUIRE(lastOf("WITH c(i, v) AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT v FROM c ORDER BY i;") ==
            prefix +
                "constexpr auto c__i = colalias_a{};\n"
                "constexpr auto c__v = colalias_b{};\n"
                "auto rows = storage.with(cte<cte_0>(\"i\", \"v\").as(union_all(select(columns(&U::id >>= c__i, &U::x "
                ">>= c__v)), select(columns(&T::id, &T::a)))), select(as_optional(column<cte_0>(c__v)), "
                "order_by(column<cte_0>(c__i))));");
    REQUIRE(lastOf("WITH c AS (SELECT y FROM u UNION ALL SELECT b FROM t) SELECT y FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::y), select(&T::b))), "
                     "select(as_optional(column<cte_0>(&U::y))));");
    REQUIRE(lastOf("WITH d AS (SELECT id, a FROM t), c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM d) "
                   "SELECT x FROM c ORDER BY id;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n"
                     "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&T::id, &T::a))), "
                     "cte<cte_1>().as(union_all(select(columns(&U::id, &U::x)), select(columns(column<cte_0>(&T::id), "
                     "column<cte_0>(&T::a)))))), select(as_optional(column<cte_1>(&U::x)), "
                     "order_by(column<cte_1>(&U::id))));");
    REQUIRE(lastOf("WITH c AS (SELECT x FROM u UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a) SELECT x FROM "
                   "c;") == prefix +
                                "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::x), select(&U::x, "
                                "left_join<U>(on(c(&U::id) == &T::a))))), select(as_optional(column<cte_0>(&U::x))));");
    REQUIRE(lastOf("WITH c AS (SELECT x FROM u UNION ALL SELECT id FROM t) SELECT x FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::x), select(&T::id))), "
                     "select(column<cte_0>(&U::x)));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, x FROM u) SELECT x FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(columns(&U::id, &U::x)), "
                     "select(columns(&U::id, &U::x)))), select(column<cte_0>(&U::x)));");
}

// A bare column a later arm of a compound CTE reads off an earlier CTE joined to a table is the
// column of that CTE when the table names no such column, so the nullable `a` of `d` widens `x`
// the way `d.a` does (card 743).
TEST_CASE("codegen: a compound CTE column a later arm reads bare off a joined earlier CTE is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    REQUIRE(generateLastOfBatch(std::string(tables) +
                                "WITH d AS (SELECT id, a FROM t), c AS (SELECT x FROM u UNION ALL SELECT a FROM d "
                                "JOIN u ON u.id = 7) SELECT x FROM c;")
                .code == "using namespace sqlite_orm::literals;\n"
                         "using cte_0 = decltype(1_ctealias);\n"
                         "using cte_1 = decltype(2_ctealias);\n"
                         "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&T::id, &T::a))), "
                         "cte<cte_1>().as(union_all(select(&U::x), select(column<cte_0>(&T::a), "
                         "join<U>(on(c(&U::id) == 7)))))), select(as_optional(column<cte_1>(&U::x))));");
}

// The field the body of a CTE writes for a computed column is the type sqlite_orm gives the
// expression, so the `bool` of `a > 1` in a compound CTE read the NULL of a nullable `a` back as false
// (card 709). Such a column is widened where it is read whichever arm computes the NULL, the driving
// one too, and an arm with no FROM as well; `a IS NULL`, never NULL, leaves it as it is.
TEST_CASE("codegen: a column of a compound CTE an arm computes a NULL into is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(c(&T::a) > 1 >>= c__v), select(1, "
                "from<T>()))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(c(&T::a) > 1 >>= c__v), "
                "select(c(&T::a) > 1))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a + 1 AS v FROM t UNION ALL SELECT x FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(c(&T::a) + 1 >>= c__v), "
                "select(&U::x))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, a > 1 AS v FROM t UNION ALL SELECT id, 1 FROM u) SELECT id, v FROM c;") ==
            prefix + "constexpr auto c__id = colalias_a{};\n"
                     "constexpr auto c__v = colalias_b{};\n"
                     "auto rows = storage.with(cte<cte_0>(\"id\", \"v\").as(union_all(select(columns(&T::id >>= c__id, "
                     "c(&T::a) > 1 >>= c__v)), select(columns(&U::id, 1)))), select(columns(column<cte_0>(c__id), "
                     "as_optional(column<cte_0>(c__v)))));");
    REQUIRE(lastOf("WITH c AS (SELECT x AS v FROM u UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::x), select(c(&T::a) > 1))), "
                     "select(as_optional(column<cte_0>(&U::x))));");
    REQUIRE(lastOf("WITH c AS (SELECT x AS v FROM u UNION ALL SELECT 1 / 0) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::x), select(c(1) / 0))), "
                     "select(as_optional(column<cte_0>(&U::x))));");
    REQUIRE(lastOf("WITH c AS (SELECT x AS v FROM u UNION ALL SELECT a IS NULL FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::x), select(is_null(&T::a)))), "
                     "select(column<cte_0>(&U::x)));");
}

// A CASE with no ELSE answers NULL where it takes no branch, but the field the body of a CTE writes
// for it is the `R` of its `case_<R>`, so `CASE WHEN a > 1 THEN 1 END AS v` read that NULL back as 0
// (card 756): as the driving arm of a compound, as an arm beside a driving literal, and as the column
// of a single SELECT. Such a column is widened where it is read; a CASE with an ELSE that holds no NULL
// leaves it as it is.
TEST_CASE("codegen: a CASE column of a CTE that may answer NULL is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 1 END AS v FROM t UNION ALL SELECT x FROM u) SELECT v FROM "
                   "c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(case_<int>().when("
                     "c(&T::a) > 1, then(1)).end(), nullptr) >>= c__v), select(&U::x))), "
                     "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT CASE WHEN a > 1 THEN 2 END FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(1 >>= c__v), "
                     "select(case_<int>().when(c(&T::a) > 1, then(2)).end()))), "
                     "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 1 END AS v FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(case_<int>().when(c(&T::a) > 1, "
                     "then(1)).end() >>= c__v)), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 'q' END AS v FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(case_<std::string>().when(c(&T::a) > 1, "
                     "then(\"q\")).end() >>= c__v)), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 1 ELSE 0 END AS v FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(case_<int>().when(c(&T::a) > 1, "
                     "then(1)).else_(0).end() >>= c__v)), select(column<cte_0>(c__v)));");
}

// A three-argument iif answers NULL where the value it picks is NULL, but the field the body of a CTE
// writes for it is the common type of the two values, so `iif(id > 0, (SELECT u.x FROM u WHERE u.id = a),
// 0)` read the NULL of a subquery with no row back as 0 (card 777): as the column of a single SELECT,
// named by the CTE's column list or by an alias, as the driving arm of a compound, and beside a string
// literal. Such a column is widened where it is read, as a CASE is; an iif between two literals leaves
// it as it is.
TEST_CASE("codegen: an iif column of a CTE that may pick NULL is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__v = colalias_a{};\n";
    const std::string iifOverX = "iif(c(&T::id) > 0, select(&U::x, from<U>(), where(c(&U::id) == &T::a)), 0)";
    REQUIRE(lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t) SELECT v "
                   "FROM c;") == prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(" + iifOverX +
                                     " >>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) AS v FROM t) SELECT v "
                   "FROM c;") == prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(" + iifOverX +
                                     " >>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t UNION ALL "
                   "SELECT 4) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(" + iifOverX +
                " >>= c__v, from<T>()), select(4))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.y FROM u WHERE u.id = t.a), 'n') FROM t) SELECT v "
                   "FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(iif(c(&T::id) > 0, select(&U::y, "
                     "from<U>(), where(c(&U::id) == &T::a)), \"n\") >>= c__v, from<T>())), "
                     "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT iif(t.id > 1, 7, 0) FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"v\").as(select(iif(c(&T::id) > 1, 7, 0) >>= c__v)), "
                     "select(column<cte_0>(c__v)));");
}

// An operator over a scalar subquery, a CASE or a three-argument iif answers the NULL of the value
// they pick, but the field the body of a CTE writes for it is the type the operator is generated as,
// so `(SELECT u.x FROM u WHERE u.id = t.a) + 1` read the NULL of a subquery with no row back as 0
// (card 784), and so did a subquery over a nullable column, an iif picking one, a call that
// propagates a NULL and the driving arm of a compound. Such a column is widened where it is read; a
// `count(*)` subquery and a CASE between two literals leave it as it is.
TEST_CASE("codegen: a CTE column computed over a picked value that may be NULL is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__v = colalias_a{};\n"
                               "auto rows = storage.with(cte<cte_0>(\"v\").as(";
    const std::string xOfA = "select(&U::x, from<U>(), where(c(&U::id) == &T::a))";
    REQUIRE(lastOf("WITH c(v) AS (SELECT (SELECT u.x FROM u WHERE u.id = t.a) + 1 FROM t) SELECT v FROM c;") ==
            prefix + "select(c(" + xOfA + ") + 1 >>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT CASE WHEN t.id > 0 THEN (SELECT u.x FROM u WHERE u.id = t.a) ELSE 0 END + 1 "
                   "FROM t) SELECT v FROM c;") ==
            prefix + "select(case_<int>().when(c(&T::id) > 0, then(" + xOfA +
                ")).else_(0).end() + 1 >>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) + 1 FROM t) SELECT v "
                   "FROM c;") == prefix + "select(iif(c(&T::id) > 0, " + xOfA +
                                     ", 0) + 1 >>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT (SELECT t2.a FROM t t2 WHERE t2.id = t.id) + 1 FROM t) SELECT v FROM c;") ==
            prefix + "select(c(select(alias_column<alias_a<T>>(&T::a), from<alias_a<T>>(), "
                     "where(alias_column<alias_a<T>>(&T::id) == &T::id))) + 1 >>= c__v, from<T>())), "
                     "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT iif(t.id > 0, t.a, 0) + 1 FROM t) SELECT v FROM c;") ==
            prefix + "select(iif(c(&T::id) > 0, &T::a, 0) + 1 >>= c__v)), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT upper((SELECT u.y FROM u WHERE u.id = t.a)) FROM t) SELECT v FROM c;") ==
            prefix + "select(upper(select(&U::y, from<U>(), where(c(&U::id) == &T::a))) >>= c__v, from<T>())), "
                     "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT (SELECT u.x FROM u WHERE u.id = t.a) + 1 FROM t UNION ALL SELECT 4) SELECT v "
                   "FROM c;") ==
            prefix + "union_all(select(c(" + xOfA +
                ") + 1 >>= c__v, from<T>()), select(4))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT (SELECT count(*) FROM u WHERE u.id = t.a) + 1 FROM t) SELECT v FROM c;") ==
            prefix + "select(c(select(count<U>(), from<U>(), where(c(&U::id) == &T::a))) + 1 >>= c__v, "
                     "from<T>())), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT CASE WHEN t.id > 1 THEN 7 ELSE 0 END + 1 FROM t) SELECT v FROM c;") ==
            prefix + "select(case_<int>().when(c(&T::id) > 1, then(7)).else_(0).end() + 1 >>= c__v)), "
                     "select(column<cte_0>(c__v)));");
}

// A NULL arm is generated as `nullptr`, which the widening of a compound the caller reads leaves be,
// while sqlite_orm types a column of a compound CTE by the first arm alone, so `'q' AS v UNION ALL NULL`
// read the NULL back as "" (card 736). Such a column is widened where it is read, a column the driving
// arm gives a literal too; two literals leave it as it is.
TEST_CASE("codegen: a column of a compound CTE a NULL arm reads into is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT NULL) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), select(nullptr))), "
                "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT NULL) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(1 >>= c__v), select(nullptr))), "
                "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS p, 'q' AS v UNION ALL SELECT NULL, NULL) SELECT p, v FROM c;") ==
            prefix +
                "constexpr auto c__p = colalias_a{};\n"
                "constexpr auto c__v = colalias_b{};\n"
                "auto rows = storage.with(cte<cte_0>(\"p\", \"v\").as(union_all(select(columns(1 >>= c__p, \"q\" "
                ">>= c__v)), select(columns(nullptr, nullptr)))), select(columns(as_optional(column<cte_0>(c__p)), "
                "as_optional(column<cte_0>(c__v)))));");
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT b FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), select(&T::b))), "
                "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT y FROM u UNION ALL SELECT NULL FROM t) SELECT y FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&U::y), "
                     "select(cast<std::string>(nullptr), from<T>()))), select(as_optional(column<cte_0>(&U::y))));");
    REQUIRE(lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, NULL FROM t) SELECT id, x FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(columns(&U::id, &U::x)), "
                     "select(columns(&T::id, cast<int64_t>(nullptr))))), select(columns(column<cte_0>(&U::id), "
                     "as_optional(column<cte_0>(&U::x)))));");
    REQUIRE(lastOf("WITH c AS (SELECT y FROM u UNION ALL SELECT NULL), d AS (SELECT y FROM c) SELECT y FROM d;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n"
                     "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(union_all(select(&U::y), "
                     "select(cast<std::string>(nullptr)))), cte<cte_1>().as(select(column<cte_0>(&U::y)))), "
                     "select(as_optional(column<cte_1>(&U::y))));");
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT 'r') SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), select(\"r\"))), "
                "select(column<cte_0>(c__v)));");
}

// sqlite_orm types a column of a compound CTE by the driving arm alone, so a NULL there typed it as the
// `std::nullptr_t` of `nullptr` and read every row back as `nullptr` (card 757). The driving arm reads
// such a NULL as the `std::optional` of the type the other arms share, or of the widest of their
// arithmetic types; arms of no common type, and a body of one SELECT, leave the `nullptr` as written.
TEST_CASE("codegen: a NULL the driving arm of a compound CTE gives a column is typed by the other arms") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT 'q') SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::string>() >>= "
                "c__v), select(\"q\"))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT NULL UNION ALL SELECT y FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::string>() >>= "
                "c__v), select(&U::y))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT b FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::string>() >>= "
                "c__v), select(&T::b))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS p, NULL AS v UNION ALL SELECT 2, 'q') SELECT p, v FROM c;") ==
            prefix + "constexpr auto c__p = colalias_a{};\n"
                     "constexpr auto c__v = colalias_b{};\n"
                     "auto rows = storage.with(cte<cte_0>(\"p\", \"v\").as(union_all(select(columns(1 >>= c__p, "
                     "std::optional<std::string>() >>= c__v)), select(columns(2, \"q\")))), "
                     "select(columns(column<cte_0>(c__p), column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(&U::x))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT rowid FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(rowid<U>()))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x FROM u UNION ALL SELECT 2.5) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<double>() >>= c__v), "
                "select(&U::x), select(2.5))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<bool>() >>= c__v), "
                "select(c(&T::a) > 1))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT NULL UNION ALL SELECT 'q') SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::string>() >>= "
                "c__v), select(nullptr), select(\"q\"))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH RECURSIVE c(n) AS (SELECT NULL UNION ALL SELECT 1 FROM c WHERE n IS NULL) SELECT n FROM c;") ==
            prefix +
                "constexpr auto c__n = colalias_a{};\n"
                "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(std::optional<int>() >>= "
                "c__n), select(1, where(is_null(column<cte_0>(c__n)))))), select(column<cte_0>(c__n)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT 1 UNION ALL SELECT 'q') SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(nullptr >>= c__v), select(1), "
                "select(\"q\"))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(select(nullptr >>= c__v)), "
                "select(column<cte_0>(c__v)));");
}

// The arms after a NULL driving arm of a compound CTE were typed by what a compound the caller reads
// types them as, which names no type for a call sqlite_orm types an `std::unique_ptr`, a COALESCE or a
// NULLIF of arguments typed apart, a blob literal or a column of an earlier CTE whose driving arm is a
// NULL, so the column stayed `nullptr` and read every row back as `nullptr` (card 769). Such an arm is
// typed by the value SQLite computes there.
TEST_CASE("codegen: a NULL the driving arm of a compound CTE gives a column is typed by the value of a call, a "
          "blob or an earlier CTE column after it") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT max(x) FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(max(&U::x)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT min(y) FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::string>() >>= "
                "c__v), select(min(&U::y)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT sum(a) FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(sum(&T::a)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT abs(a) FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(sqlite_orm::abs(&T::a)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT abs(-2.5)) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<double>() >>= c__v), "
                "select(sqlite_orm::abs(-2.5)))), select(column<cte_0>(c__v)));");
    REQUIRE(
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT sum(x) FROM u UNION ALL SELECT 2.5) SELECT v FROM c;") ==
        prefix + aliasV +
            "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<double>() >>= c__v), "
            "select(sum(&U::x)), select(2.5))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT nullif(a, 0) FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(nullif(&T::a, 0)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT coalesce(b, 'd') FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::string>() >>= "
                "c__v), select(coalesce(&T::b, \"d\")))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT coalesce(a, 5) FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_t>() >>= c__v), "
                "select(coalesce(&T::a, 5)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x'41') SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::vector<char>>() "
                ">>= c__v), select(std::vector<char>{'\\x41'}))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT 'q'), d AS (SELECT NULL AS w UNION ALL SELECT v "
                   "FROM c) SELECT w FROM d;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n" + aliasV +
                "constexpr auto d__w = colalias_b{};\n"
                "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(union_all(select(std::optional<std::"
                "string>() >>= c__v), select(\"q\"))), cte<cte_1>(\"w\").as(union_all(select(std::optional<std::"
                "string>() >>= d__w), select(column<cte_0>(c__v))))), select(column<cte_1>(d__w)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x FROM u), d AS (SELECT NULL AS w UNION ALL SELECT v "
                   "FROM c) SELECT w FROM d;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n" + aliasV +
                "constexpr auto d__w = colalias_b{};\n"
                "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(union_all(select(std::optional<int64_"
                "t>() >>= c__v), select(&U::x))), cte<cte_1>(\"w\").as(union_all(select(std::optional<int64_t>() >>= "
                "d__w), select(column<cte_0>(c__v))))), select(column<cte_1>(d__w)));");
}

// A NULL driving arm of a compound CTE whose later arms share no C++ type — an INTEGER column beside a
// string — stays `nullptr`, and so reads every row back as `nullptr`: the warning underlines that NULL
// (card 769). Arms that are all NULL, and a NULL whose arms do share a type, are not warned of.
TEST_CASE("codegen: a NULL the driving arm of a compound CTE gives a column of no common type is warned of") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto generated = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql));
    };
    const CodegenWarning with{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                              "namespace sqlite_orm::literals` scope for `_ctealias`"};
    const auto untypedNull = [](size_t column) {
        return CodegenWarning{"the NULL the first SELECT of CTE `c` gives this column is generated as `nullptr`: the "
                              "values the other SELECTs give it share no C++ type known here, and sqlite_orm types a "
                              "column of a CTE by its first SELECT alone, so every row reads it back as `nullptr`",
                              SourceLocation{1, column},
                              4};
    };
    const auto mixed = generated("WITH c AS (SELECT NULL AS v UNION ALL SELECT a FROM t UNION ALL SELECT 'q') "
                                 "SELECT v FROM c;");
    REQUIRE(mixed.code == "using namespace sqlite_orm::literals;\n"
                          "using cte_0 = decltype(1_ctealias);\n"
                          "constexpr auto c__v = colalias_a{};\n"
                          "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(nullptr >>= c__v), "
                          "select(&T::a), select(\"q\"))), select(column<cte_0>(c__v)));");
    REQUIRE(mixed.warnings == std::vector<CodegenWarning>{untypedNull(155), with});
    REQUIRE(generated("WITH c AS (SELECT 1 AS p, NULL AS v UNION ALL SELECT 2, a FROM t UNION ALL SELECT 3, 'q') "
                      "SELECT p, v FROM c;")
                .warnings == std::vector<CodegenWarning>{untypedNull(163), with});
    REQUIRE(
        generated("WITH c AS (SELECT NULL AS v UNION ALL SELECT 1 UNION ALL SELECT 'q') SELECT v FROM c;").warnings ==
        std::vector<CodegenWarning>{untypedNull(155), with});
    REQUIRE(generated("WITH c AS (SELECT NULL AS v UNION ALL SELECT NULL) SELECT v FROM c;").warnings ==
            std::vector<CodegenWarning>{with});
    REQUIRE(generated("WITH c AS (SELECT NULL AS v UNION ALL SELECT max(x) FROM u) SELECT v FROM c;").warnings ==
            std::vector<CodegenWarning>{with});
}

// sqlite_orm types a column of a compound CTE by the driving arm alone, so an arm after it of a wider
// arithmetic type was read back narrowed: `a > 1 UNION SELECT 2` read the 2 as `true` and `1 UNION
// SELECT a + 0.5` the 7.5 as 7 (card 753). The driving arm gives such a column as `ifnull<T>(expr,
// nullptr)`, T the widest arithmetic type of the arms, which SQLite answers with the value of `expr`
// itself. An arithmetic operator over integers is an integer in SQLite, so `n + 1` of a recursive CTE
// over `SELECT 1` leaves the column as it is; a driving arm of the widest type, arms of one type, or of
// no arithmetic type, leave it too.
TEST_CASE("codegen: a column of a compound CTE is widened to the widest arithmetic type of its arms") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    const std::string aliasN = "constexpr auto c__n = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION SELECT 2 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_(select(ifnull<int>(c(&T::a) > 1, nullptr) >>= "
                "c__v), select(2, from<T>()))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v FROM t UNION SELECT a + 0.5 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_(select(ifnull<double>(1, nullptr) >>= c__v, "
                "from<T>()), select(c(&T::a) + 0.5))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT 2.5) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<double>(1, nullptr) >>= "
                "c__v), select(2.5))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c(v) AS (SELECT a > 1 FROM t UNION ALL SELECT 2 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int>(c(&T::a) > 1, nullptr) "
                ">>= c__v), select(2, from<T>()))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v, id FROM t UNION ALL SELECT 5, id FROM t) SELECT v, id FROM c;") ==
            prefix + aliasV + "constexpr auto c__id = colalias_b{};\n" +
                "auto rows = storage.with(cte<cte_0>(\"v\", \"id\").as(union_all(select(columns(ifnull<int>(c(&T::a) "
                "> 1, nullptr) >>= c__v, &T::id >>= c__id)), select(columns(5, &T::id)))), "
                "select(columns(as_optional(column<cte_0>(c__v)), column<cte_0>(c__id))));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT id FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(c(&T::a) > 1, "
                "nullptr) >>= c__v), select(&T::id))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a & 1 AS v FROM t UNION ALL SELECT 3000000000 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(c(&T::a) & 1, "
                "nullptr) >>= c__v), select(3000000000, from<T>()))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 1 END AS v FROM t UNION ALL SELECT 2.5 FROM t) "
                   "SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<double>(case_<int>().when("
                "c(&T::a) > 1, then(1)).end(), nullptr) >>= c__v), select(2.5, from<T>()))), "
                "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT NULL FROM t UNION ALL SELECT 3 FROM t) "
                   "SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int>(c(&T::a) > 1, nullptr) "
                ">>= c__v), select(nullptr, from<T>()), select(3, from<T>()))), "
                "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 0.5 FROM c WHERE n < 3) SELECT n FROM c;") ==
            prefix + aliasN +
                "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(ifnull<double>(1, nullptr) "
                ">>= c__n), select(column<cte_0>(c__n) + 0.5, where(column<cte_0>(c__n) < 3)))), "
                "select(column<cte_0>(c__n)));");
    REQUIRE(lastOf("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM c WHERE n < 3) SELECT n FROM c;") ==
            prefix + aliasN +
                "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(1 >>= c__n), "
                "select(column<cte_0>(c__n) + 1, where(column<cte_0>(c__n) < 3)))), select(column<cte_0>(c__n)));");
    REQUIRE(lastOf("WITH c AS (SELECT a + 1 AS v FROM t UNION ALL SELECT 0.5 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(c(&T::a) + 1 >>= c__v), "
                "select(0.5, from<T>()))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v FROM t UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(1 >>= c__v, from<T>()), "
                "select(c(&T::a) > 1))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(c(&T::a) > 1 >>= c__v), "
                "select(c(&T::a) > 1))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(select(c(&T::a) > 1 >>= c__v)), "
                "select(as_optional(column<cte_0>(c__v))));");
    // The hint explains the widening at the column of the driving arm.
    REQUIRE(generateLastOfBatch("WITH c AS (SELECT 1 AS v UNION ALL SELECT 2.5) SELECT v FROM c;").comments ==
            std::vector<CodegenComment>{CodegenComment{
                "The driving arm of a compound CTE body gives this column as `ifnull<T>(expr, nullptr)`, T the "
                "widest arithmetic type the arms of the column come out as: sqlite_orm types a column of a CTE by "
                "its driving arm alone, which read the values of the other arms back narrowed (`a > 1 UNION "
                "SELECT 2` read the 2 back as `true`). IFNULL with a NULL fallback answers an expression of no "
                "affinity unchanged, its type and its NULL included, where a CAST to REAL would turn the integer "
                "1 into 1.0 for whatever reads the CTE; a column or a CAST, which give the column of the CTE an "
                "affinity, is left as written.",
                SourceLocation{1, 19},
                1}});
}

// A column the driving arm of a compound CTE gives as a column reference is named by its member, and
// sqlite_orm types `column<cte_0>(&T::id)` by that member whatever the body gives; a CAST gives the column
// of the CTE an affinity IFNULL would drop: `id AS v UNION ALL SELECT 2.5` read the 2.5 back as 2 (card 771).
// The body is left as written, and the result columns the caller reads — of the outer select, of the
// arms of an outer compound, of a star spelled out, through a later CTE reading the column — read it as
// `ifnull<T>(column, nullptr)`; a WHERE keeps the column itself. A driving arm sqlite_orm types by a
// reduction of its own, `coalesce(a, 1)` or `abs(a)`, is typed by its value and widened in the body.
// A literal arm beside such a column is given as `c(literal) + 0` to keep the affinity (card 772).
TEST_CASE("codegen: a column reference or a CAST driving a compound CTE is widened where the CTE is read") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::id), select(c(2.5) + 0, "
                     "from<T>()))), "
                     "select(ifnull<std::optional<double>>(column<cte_0>(&T::id), nullptr)));");
    REQUIRE(lastOf("WITH c AS (SELECT t.a AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT c.v FROM c;") ==
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::a), select(c(2.5) + 0, from<T>()))), "
                "select(ifnull<std::optional<double>>(column<cte_0>(&T::a), nullptr)));");
    REQUIRE(lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT a + 0.5 FROM t) SELECT v FROM c WHERE v = '7';") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::a), select(c(&T::a) + 0.5))), "
                     "select(ifnull<std::optional<double>>(column<cte_0>(&T::a), nullptr), "
                     "where(column<cte_0>(&T::a) == \"7\")));");
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<int64_t>(&T::a) >>= c__v), "
                "select(c(2.5) + 0))), select(as_optional(ifnull<double>(column<cte_0>(c__v), nullptr))));");
    REQUIRE(lastOf("WITH c AS (SELECT a AS v, id FROM t UNION ALL SELECT 2.5, id FROM t) SELECT v, id FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(columns(&T::a, &T::id)), "
                     "select(columns(c(2.5) + 0, &T::id)))), "
                     "select(columns(ifnull<std::optional<double>>(column<cte_0>(&T::a), "
                     "nullptr), column<cte_0>(&T::id))));");
    REQUIRE(lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT * FROM c;") ==
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::a), select(c(2.5) + 0, from<T>()))), "
                "select(ifnull<std::optional<double>>(column<cte_0>(&T::a), nullptr)));");
    REQUIRE(lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c UNION ALL "
                   "SELECT 0.5;") ==
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::a), select(c(2.5) + 0, from<T>()))), "
                "select(union_all(select(ifnull<std::optional<double>>(column<cte_0>(&T::a), nullptr)), "
                "select(0.5))));");
    REQUIRE(lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 2.5 FROM t), d AS (SELECT v FROM c) "
                   "SELECT v FROM d;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n"
                     "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(union_all(select(&T::id), "
                     "select(c(2.5) + 0, "
                     "from<T>()))), cte<cte_1>().as(select(column<cte_0>(&T::id)))), "
                     "select(ifnull<std::optional<double>>(column<cte_1>(&T::id), nullptr)));");
    REQUIRE(lastOf("WITH RECURSIVE c(n) AS (SELECT id FROM t UNION ALL SELECT n + 0.5 FROM c WHERE n < 2) "
                   "SELECT n FROM c;") ==
            prefix + "constexpr auto c__n = colalias_a{};\n"
                     "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(&T::id >>= c__n), "
                     "select(column<cte_0>(c__n) + 0.5, where(column<cte_0>(c__n) < 2)))), "
                     "select(ifnull<std::optional<double>>(column<cte_0>(c__n), nullptr)));");
    REQUIRE(lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 1 FROM t) SELECT v FROM c;") ==
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::id), select(c(1) + 0, from<T>()))), "
                "select(column<cte_0>(&T::id)));");
    REQUIRE(lastOf("WITH c AS (SELECT coalesce(a, 1) AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<std::optional<double>>("
                "coalesce(&T::a, 1), nullptr) >>= c__v), select(2.5, from<T>()))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT abs(a) AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<std::optional<double>>("
                "sqlite_orm::abs(&T::a), nullptr) >>= c__v), select(2.5, from<T>()))), "
                "select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT coalesce(a, 1) AS v FROM t UNION ALL SELECT 2 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(coalesce(&T::a, 1) >>= c__v), "
                "select(2, from<T>()))), select(column<cte_0>(c__v)));");
    // The hints explain the CAST of the literal arm and the widening at the column the caller reads.
    REQUIRE(generateLastOfBatch(std::string(tables) +
                                "WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;")
                .comments ==
            std::vector<CodegenComment>{
                CodegenComment{
                    "A literal in an arm of a compound CTE body is generated as `c(literal) + 0`: the driving arm "
                    "gives the column of the CTE a numeric affinity, sqlite_orm binds the literal, and sqlite3 3.45 "
                    "and later take that affinity away for a bound parameter in an arm, which may hold text "
                    "(`CAST(a AS INTEGER) AS v UNION ALL SELECT 2.5` then answers `v = '7'` with no row). Adding 0 "
                    "keeps the value, holds a number and, like the literal, gives the arm no affinity of its own: a "
                    "CAST would, and `v = '3'` would then match `SELECT 3`.",
                    SourceLocation{1, 187},
                    3},
                CodegenComment{
                    "This column of a compound CTE is read back as `ifnull<T>(column, nullptr)`, T the widest "
                    "arithmetic type the arms of the column come out as: its driving arm gives it as a column "
                    "reference or a CAST, which sqlite_orm types by that column (`id AS v UNION ALL SELECT 2.5` read "
                    "the 2.5 back as 2), and IFNULL there would drop the affinity the column of the CTE takes from it. "
                    "Written where the row is read, IFNULL with a NULL fallback answers the value unchanged, its NULL "
                    "included.",
                    SourceLocation{1, 206},
                    1}});
}

// sqlite_orm binds a literal, and a bare bound parameter in an arm of a compound takes the affinity of
// the column of the CTE away in sqlite3 3.45 and later: `CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT
// 2.5` answered `v = '7'` with no row, where sqlite3 3.51 finds the 7 (card 772). Beside a driving column
// reference or CAST of an arithmetic type every numeric literal arm is given as `c(literal) + 0`, which
// has no affinity of its own either, a NULL arm as a CAST to the type of the driving arm, and a blob arm,
// which has no such form, is warned about; a string literal and a driving expression, which have no
// such affinity to keep, stay. A TEXT driving column or CAST loses its affinity to a bound string or NULL
// the same way (`CAST(a AS TEXT) AS v UNION ALL SELECT '7'` answered `v = 7` with no row, card 778): a
// string arm is given as `c(literal) || ""`, a NULL arm as `cast<std::string>(nullptr)`, a blob arm is
// warned about, and a numeric arm, which takes the affinity away in SQLite as well, stays.
TEST_CASE("codegen: a literal arm of a compound CTE keeps the affinity of a driving column or CAST") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    const std::string whereV = "select(count<cte_0>(), where(column<cte_0>(c__v) == \"7\")));";
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5) "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<int64_t>(&T::a) >>= c__v), "
                "select(c(2.5) + 0))), " +
                whereV);
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION SELECT 3 FROM t UNION SELECT TRUE) "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_(select(cast<int64_t>(&T::a) >>= c__v), "
                "select(c(3) + 0, from<T>()), select(c(true) + 0))), " +
                whereV);
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS REAL) AS v FROM t UNION ALL SELECT -2.5 UNION ALL SELECT 3000000000) "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<double>(&T::a) >>= c__v), "
                "select(c(-2.5) + 0), select(c(3000000000) + 0))), " +
                whereV);
    REQUIRE(lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5) SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::a), select(c(2.5) + 0))), "
                     "select(count<cte_0>(), where(column<cte_0>(&T::a) == \"7\")));");
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v, b FROM t UNION ALL SELECT 2.5, 'z') "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV + "constexpr auto c__b = colalias_b{};\n" +
                "auto rows = storage.with(cte<cte_0>(\"v\", \"b\").as(union_all(select(columns(cast<int64_t>(&T::a) "
                ">>= c__v, &T::b >>= c__b)), select(columns(c(2.5) + 0, c(\"z\") || \"\")))), " +
                whereV);
    REQUIRE(lastOf("WITH RECURSIVE c(n) AS (SELECT CAST(a AS INTEGER) FROM t UNION ALL SELECT 2.5 FROM c WHERE n < 2) "
                   "SELECT count(*) FROM c WHERE n = '7';") ==
            prefix + "constexpr auto c__n = colalias_a{};\n" +
                "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(cast<int64_t>(&T::a) >>= "
                "c__n), select(c(2.5) + 0, where(column<cte_0>(c__n) < 2)))), "
                "select(count<cte_0>(), where(column<cte_0>(c__n) == \"7\")));");
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT NULL) "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<int64_t>(&T::a) >>= c__v), "
                "select(cast<int64_t>(nullptr)))), " +
                whereV);
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS REAL) AS v FROM t UNION ALL SELECT NULL UNION ALL SELECT 3) "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<double>(&T::a) >>= c__v), "
                "select(cast<double>(nullptr)), select(c(3) + 0))), " +
                whereV);
    REQUIRE(lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT NULL) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::id), "
                     "select(cast<int64_t>(nullptr)))), select(column<cte_0>(&T::id)));");
    const CodegenWarning withWarning{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and "
                                     "`using namespace sqlite_orm::literals` scope for `_ctealias`"};
    const CodeGenResult blobArm =
        generateLastOfBatch(std::string(tables) + "WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL "
                                                  "SELECT x'01') SELECT count(*) FROM c WHERE v = '7';");
    REQUIRE(blobArm.code == prefix + aliasV +
                                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<int64_t>(&T::a) "
                                ">>= c__v), select(std::vector<char>{'\\x01'}))), " +
                                whereV);
    REQUIRE(
        blobArm.warnings ==
        std::vector<CodegenWarning>{
            CodegenWarning{
                "blob literal in an arm of a compound CTE after a column of a numeric affinity: sqlite_orm binds it, "
                "and a bound parameter in an arm takes that affinity away in sqlite3 3.45 and later, where the blob "
                "literal keeps it (`CAST(a AS INTEGER) AS v UNION ALL SELECT x'01'` then answers `v = '7'` with no "
                "row); a CAST or an arithmetic result would turn the blob into a number, so the arm is left bound",
                SourceLocation{1, 126},
                5},
            withWarning});
    const std::string whereV7 = "select(count<cte_0>(), where(column<cte_0>(c__v) == 7)));";
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT '7') "
                   "SELECT count(*) FROM c WHERE v = 7;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<std::string>(&T::a) >>= c__v), "
                "select(c(\"7\") || \"\"))), " +
                whereV7);
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT NULL) "
                   "SELECT count(*) FROM c WHERE v = 7;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<std::string>(&T::a) >>= c__v), "
                "select(cast<std::string>(nullptr)))), " +
                whereV7);
    REQUIRE(lastOf("WITH c AS (SELECT b AS v FROM t UNION ALL SELECT 'xyz' UNION ALL SELECT NULL) "
                   "SELECT count(*) FROM c WHERE v = 'xyz';") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::b), select(c(\"xyz\") || \"\"), "
                     "select(cast<std::string>(nullptr)))), "
                     "select(count<cte_0>(), where(column<cte_0>(&T::b) == \"xyz\")));");
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT 7) "
                   "SELECT count(*) FROM c WHERE v = 7;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<std::string>(&T::a) >>= c__v), "
                "select(7))), " +
                whereV7);
    const CodeGenResult textBlobArm =
        generateLastOfBatch(std::string(tables) + "WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL "
                                                  "SELECT x'01') SELECT count(*) FROM c WHERE v = 7;");
    REQUIRE(textBlobArm.code == prefix + aliasV +
                                    "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<std::string>("
                                    "&T::a) >>= c__v), select(std::vector<char>{'\\x01'}))), " +
                                    whereV7);
    REQUIRE(textBlobArm.warnings ==
            std::vector<CodegenWarning>{
                CodegenWarning{
                    "blob literal in an arm of a compound CTE after a column of TEXT affinity: sqlite_orm binds it, "
                    "and a bound parameter in an arm takes that affinity away in sqlite3 3.45 and later, where the "
                    "blob literal keeps it (`CAST(a AS TEXT) AS v UNION ALL SELECT x'01'` then answers `v = 7` with no "
                    "row); a CAST AS BLOB may hold a number and a concatenation would turn the blob into text, so the "
                    "arm is left bound",
                    SourceLocation{1, 123},
                    5},
                withWarning});
    REQUIRE(generateLastOfBatch(std::string(tables) +
                                "WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT '7' UNION ALL "
                                "SELECT NULL) SELECT count(*) FROM c WHERE v = 7;")
                .comments ==
            std::vector<CodegenComment>{
                CodegenComment{
                    "A string in an arm of a compound CTE body is generated as `c(literal) || \"\"`: the driving arm "
                    "gives the column of the CTE TEXT affinity, sqlite_orm binds the string, and sqlite3 3.45 and "
                    "later take that affinity away for a bound parameter in an arm, which may hold a number "
                    "(`CAST(a AS TEXT) AS v UNION ALL SELECT '7'` then answers `v = 7` with no row). Appending an "
                    "empty string keeps the value, holds text and, like the literal, gives the arm no affinity of "
                    "its own: a CAST would, and `v = 7` would then match `SELECT '7'`.",
                    SourceLocation{1, 123},
                    3},
                CodegenComment{
                    "A NULL in an arm of a compound CTE body is generated as `cast<std::string>(nullptr)`: the "
                    "driving arm gives the column of the CTE TEXT affinity, sqlite_orm binds the NULL, and sqlite3 "
                    "3.45 and later take that affinity away for a bound parameter in an arm (`CAST(a AS TEXT) AS v "
                    "UNION ALL SELECT NULL` then answers `v = 7` with no row). The CAST holds text of that affinity, "
                    "and no comparison with a NULL matches whatever its affinity.",
                    SourceLocation{1, 144},
                    4}});
    // No such affinity to keep: a string literal after a numeric column, a number after a TEXT one, an
    // expression.
    REQUIRE(lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 'q') "
                   "SELECT count(*) FROM c WHERE v = '7';") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(cast<int64_t>(&T::a) >>= c__v), "
                "select(\"q\"))), " +
                whereV);
    REQUIRE(lastOf("WITH c AS (SELECT b AS v FROM t UNION ALL SELECT 2.5) SELECT count(*) FROM c WHERE v = 2.5;") ==
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(select(&T::b), select(2.5))), "
                     "select(count<cte_0>(), where(column<cte_0>(&T::b) == 2.5)));");
    REQUIRE(lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT 2.5) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<double>(c(&T::a) > 1, "
                "nullptr) >>= c__v), select(2.5))), select(as_optional(column<cte_0>(c__v))));");
}

// An arm computing a column the driving arm gives a literal read the literal as no field, so `a + 1`
// over a nullable `a` read its NULL back as 0 and `CAST(NULL AS TEXT)` as "" (card 759). Such a column
// is widened where the arm may compute a NULL over its own scope; `n + 1` of a recursive CTE over
// `SELECT 1`, `id + 1` over the rowid alias and `x + 1` over a NOT NULL `x` leave it as it is. Only what
// the arm computes counts: `abs(a)` and `max(x)` are typed `std::unique_ptr`, which holds a NULL, but the
// column is typed by the literal, and so is `w + 1` over the NULL `w` of an earlier CTE; `abs(x)` over a
// NOT NULL `x` computes none.
TEST_CASE("codegen: a literal column of a compound CTE an arm computing a NULL reads into is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasV = "constexpr auto c__v = colalias_a{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT a + 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(1, nullptr) >>= "
                "c__v), select(c(&T::a) + 1))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT CAST(NULL AS TEXT)) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), "
                "select(cast<std::string>(nullptr)))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT upper(b) FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), "
                "select(upper(&T::b)))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT u.x + 1 FROM t LEFT JOIN u ON u.id = t.a) "
                   "SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(1, nullptr) >>= "
                "c__v), select(c(&U::x) + 1, left_join<U>(on(c(&U::id) == &T::a))))), "
                "select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT id / 0 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(1, nullptr) >>= "
                "c__v), select(c(&T::id) / 0))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM c WHERE n < 3) SELECT n FROM c;") ==
            prefix +
                "constexpr auto c__n = colalias_a{};\n"
                "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(1 >>= c__n), "
                "select(column<cte_0>(c__n) + 1, where(column<cte_0>(c__n) < 3)))), select(column<cte_0>(c__n)));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT id + 1 FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(1, nullptr) >>= "
                "c__v), select(c(&T::id) + 1))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT x + 1 FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(ifnull<int64_t>(1, nullptr) >>= "
                "c__v), select(c(&U::x) + 1))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT abs(a) FROM t) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(1 >>= c__v), "
                "select(sqlite_orm::abs(&T::a)))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT max(x) FROM u WHERE 0) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(1 >>= c__v), select(max(&U::x), "
                "where(0)))), select(as_optional(column<cte_0>(c__v))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT abs(x) FROM u) SELECT v FROM c;") ==
            prefix + aliasV +
                "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(1 >>= c__v), "
                "select(sqlite_orm::abs(&U::x)))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT w + 1 FROM d) "
                   "SELECT v FROM c;") ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "using cte_1 = decltype(2_ctealias);\n"
            "constexpr auto d__w = colalias_a{};\n"
            "constexpr auto c__v = colalias_b{};\n"
            "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"w\").as(select(nullptr >>= d__w)), "
            "cte<cte_1>(\"v\").as(union_all(select(1 >>= c__v), select(column<cte_0>(d__w) + 1)))), "
            "select(as_optional(column<cte_1>(c__v))));");
}

// A column arm of a compound CTE reading a column an earlier CTE gives a NULL found no field for it, so
// the column the driving arm gives a literal read the NULL back as 0 or "" (card 762). Such a column is
// widened whatever qualifies the reference; a literal column of the earlier CTE leaves it as it is.
TEST_CASE("codegen: a literal column of a compound CTE an arm reads a NULL of an earlier CTE into is widened") {
    const auto lastOf = [](std::string_view sql) {
        return generateLastOfBatch("CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); " + std::string(sql))
            .code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "using cte_1 = decltype(2_ctealias);\n"
                               "constexpr auto d__w = colalias_a{};\n"
                               "constexpr auto c__v = colalias_b{};\n";
    REQUIRE(lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT w FROM d) "
                   "SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"w\").as(select(nullptr >>= d__w)), "
                     "cte<cte_1>(\"v\").as(union_all(select(1 >>= c__v), select(column<cte_0>(d__w))))), "
                     "select(as_optional(column<cte_1>(c__v))));");
    REQUIRE(lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 'q' AS v UNION ALL SELECT w FROM d) "
                   "SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"w\").as(select(nullptr >>= d__w)), "
                     "cte<cte_1>(\"v\").as(union_all(select(\"q\" >>= c__v), select(column<cte_0>(d__w))))), "
                     "select(as_optional(column<cte_1>(c__v))));");
    REQUIRE(lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT d.w FROM d) "
                   "SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"w\").as(select(nullptr >>= d__w)), "
                     "cte<cte_1>(\"v\").as(union_all(select(1 >>= c__v), select(column<cte_0>(d__w))))), "
                     "select(as_optional(column<cte_1>(c__v))));");
    REQUIRE(lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT z.w FROM d z) "
                   "SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"w\").as(select(nullptr >>= d__w)), "
                     "cte<cte_1>(\"v\").as(union_all(select(1 >>= c__v), select(column<cte_0>(d__w))))), "
                     "select(as_optional(column<cte_1>(c__v))));");
    REQUIRE(lastOf("WITH d AS (SELECT 2 AS w), c AS (SELECT 1 AS v UNION ALL SELECT w FROM d) SELECT v FROM c;") ==
            prefix + "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"w\").as(select(2 >>= d__w)), "
                     "cte<cte_1>(\"v\").as(union_all(select(1 >>= c__v), select(column<cte_0>(d__w))))), "
                     "select(column<cte_1>(c__v)));");
}

// A column that names no CTE was looked up in the first CTE of a FROM of CTEs alone, so a column of a
// later one a NULL arm reads into was not widened: `w` of `FROM c, d` read the NULL back as 0, and `v`
// of `FROM d, c` as "" (card 758). It is resolved in the CTE of the FROM declaring it.
TEST_CASE("codegen: an unqualified column of a later CTE of the FROM a NULL arm reads into is widened") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "using cte_1 = decltype(2_ctealias);\n"
                               "constexpr auto c__v = colalias_a{};\n";
    const std::string aliasW = "constexpr auto d__w = colalias_b{};\n";
    const std::string bothNullArms =
        "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), "
        "select(nullptr))), cte<cte_1>(\"w\").as(union_all(select(1 >>= d__w), select(nullptr)))), "
        "select(columns(as_optional(column<cte_0>(c__v)), as_optional(column<cte_1>(d__w)))));";
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT NULL), d AS (SELECT 1 AS w UNION ALL SELECT NULL) "
                   "SELECT v, w FROM c, d;") == prefix + aliasW + bothNullArms);
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT NULL), d AS (SELECT 1 AS w UNION ALL SELECT NULL) "
                   "SELECT v, w FROM d, c;") == prefix + aliasW + bothNullArms);
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v), d AS (SELECT 1 AS w UNION ALL SELECT NULL) SELECT v, w FROM c, d;") ==
            prefix + aliasW +
                "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(select(\"q\" >>= c__v)), "
                "cte<cte_1>(\"w\").as(union_all(select(1 >>= d__w), select(nullptr)))), "
                "select(columns(column<cte_0>(c__v), as_optional(column<cte_1>(d__w)))));");
    REQUIRE(lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT NULL), d AS (SELECT 1 AS w) SELECT w, v FROM d, c;") ==
            prefix + aliasW +
                "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(union_all(select(\"q\" >>= c__v), "
                "select(nullptr))), cte<cte_1>(\"w\").as(select(1 >>= d__w))), "
                "select(columns(column<cte_1>(d__w), as_optional(column<cte_0>(c__v)))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v), d AS (SELECT a > 1 AS w FROM t UNION ALL SELECT 1) "
                   "SELECT v, w FROM c, d;") ==
            prefix + aliasW +
                "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(select(1 >>= c__v)), "
                "cte<cte_1>(\"w\").as(union_all(select(c(&T::a) > 1 >>= d__w), select(1)))), "
                "select(columns(column<cte_0>(c__v), as_optional(column<cte_1>(d__w)))));");
    REQUIRE(lastOf("WITH c AS (SELECT 1 AS v), d AS (SELECT y AS w FROM u UNION ALL SELECT NULL) "
                   "SELECT w FROM c, d;") ==
            prefix + "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"v\").as(select(1 >>= c__v)), "
                     "cte<cte_1>().as(union_all(select(&U::y), select(cast<std::string>(nullptr))))), "
                     "select(as_optional(column<cte_1>(&U::y)), from<cte_0, cte_1>()));");
}

// A CTE with no column list whose driving SELECT reads a `t.*` beside an expression named by `AS` -
// `SELECT t.*, NULL AS v FROM t UNION ALL …` - was given no column list, since a star names no column,
// so nothing named `v` and the select reading it wrote `column<cte_0>(&T::v)`, which does not compile
// (card 770). The star stands for the names of the columns it reads, an earlier CTE's among them, and
// those names are the list.
TEST_CASE("codegen: a CTE reading a t.* beside an expression named by AS lists the columns of the star") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); ";
    const auto lastOf = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string aliasesIdABV = "constexpr auto c__id = colalias_a{};\n"
                                     "constexpr auto c__a = colalias_b{};\n"
                                     "constexpr auto c__b = colalias_c{};\n"
                                     "constexpr auto c__v = colalias_d{};\n";
    REQUIRE(lastOf("WITH c AS (SELECT t.*, NULL AS v FROM t UNION ALL SELECT id, a, b, 'q' FROM t) SELECT v FROM c;") ==
            prefix + aliasesIdABV +
                "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"v\").as(union_all(select(columns(&T::id "
                ">>= c__id, &T::a >>= c__a, &T::b >>= c__b, std::optional<std::string>() >>= c__v)), "
                "select(columns(&T::id, &T::a, &T::b, \"q\")))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT NULL AS v, t.* FROM t UNION ALL SELECT 'q', id, a, b FROM t) SELECT v, b FROM "
                   "c;") ==
            prefix +
                "constexpr auto c__v = colalias_a{};\n"
                "constexpr auto c__id = colalias_b{};\n"
                "constexpr auto c__a = colalias_c{};\n"
                "constexpr auto c__b = colalias_d{};\n"
                "auto rows = storage.with(cte<cte_0>(\"v\", \"id\", \"a\", \"b\").as(union_all(select(columns(std::"
                "optional<std::string>() >>= c__v, &T::id >>= c__id, &T::a >>= c__a, &T::b >>= c__b)), "
                "select(columns(\"q\", &T::id, &T::a, &T::b)))), select(columns(column<cte_0>(c__v), "
                "column<cte_0>(c__b))));");
    REQUIRE(lastOf("WITH c AS (SELECT t.*, NULL AS v, NULL AS w FROM t UNION ALL SELECT id, a, b, 'q', 5 FROM t) "
                   "SELECT v, w FROM c;") ==
            prefix + aliasesIdABV +
                "constexpr auto c__w = colalias_e{};\n"
                "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"v\", \"w\").as(union_all(select(columns("
                "&T::id >>= c__id, &T::a >>= c__a, &T::b >>= c__b, std::optional<std::string>() >>= c__v, "
                "std::optional<int>() >>= c__w)), select(columns(&T::id, &T::a, &T::b, \"q\", 5)))), "
                "select(columns(column<cte_0>(c__v), column<cte_0>(c__w))));");
    REQUIRE(lastOf("WITH c AS (SELECT x.*, NULL AS v FROM t AS x UNION ALL SELECT id, a, b, 'q' FROM t) SELECT v FROM "
                   "c;") ==
            prefix + aliasesIdABV +
                "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"v\").as(union_all(select(columns("
                "alias_column<alias_a<T>>(&T::id) >>= c__id, alias_column<alias_a<T>>(&T::a) >>= c__a, "
                "alias_column<alias_a<T>>(&T::b) >>= c__b, std::optional<std::string>() >>= c__v)), "
                "select(columns(&T::id, &T::a, &T::b, \"q\")))), select(column<cte_0>(c__v)));");
    REQUIRE(lastOf("WITH c AS (SELECT t.*, a + 1 AS v FROM t) SELECT v, b FROM c;") ==
            prefix + aliasesIdABV +
                "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"v\").as(select(columns(&T::id >>= c__id, "
                "&T::a >>= c__a, &T::b >>= c__b, c(&T::a) + 1 >>= c__v))), "
                "select(columns(as_optional(column<cte_0>(c__v)), column<cte_0>(c__b))));");
    REQUIRE(lastOf("WITH d AS (SELECT id FROM t), c AS (SELECT d.*, NULL AS v FROM d UNION ALL SELECT 9, 'q') SELECT v "
                   "FROM c;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n"
                     "constexpr auto c__id = colalias_a{};\n"
                     "constexpr auto c__v = colalias_b{};\n"
                     "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(&T::id)), cte<cte_1>(\"id\", "
                     "\"v\").as(union_all(select(columns(column<cte_0>(&T::id) >>= c__id, std::optional<std::string>() "
                     ">>= c__v)), select(columns(c(9) + 0, \"q\"))))), select(column<cte_1>(c__v)));");
    // A CTE named as the table it shadows is read as that CTE, not as the table.
    REQUIRE(lastOf("WITH t AS (SELECT 5 AS z), c AS (SELECT t.*, NULL AS v FROM t UNION ALL SELECT 6, 'q') SELECT v "
                   "FROM c;") ==
            prefix + "using cte_1 = decltype(2_ctealias);\n"
                     "constexpr auto t__z = colalias_a{};\n"
                     "constexpr auto c__z = colalias_b{};\n"
                     "constexpr auto c__v = colalias_c{};\n"
                     "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"z\").as(select(5 >>= t__z)), "
                     "cte<cte_1>(\"z\", \"v\").as(union_all(select(columns(column<cte_0>(t__z) >>= c__z, "
                     "std::optional<std::string>() >>= c__v)), select(columns(c(6) + 0, \"q\"))))), "
                     "select(column<cte_1>(c__v)));");
}

// A `t.*` beside an expression named by `AS` whose names repeat - `t.*, u.*`, `t.*, t.*`, `t.*, a + 1 AS id` -
// is not given a list made from the star: SQLite renames the repeat `id:1`, and a list written `id` twice would
// declare `c__id` twice (card 770).
TEST_CASE("codegen: a CTE reading a t.* beside an expression named by AS renames the names that repeat") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const auto generated = [tables](std::string_view sql) {
        return generateLastOfBatch(std::string(tables) + std::string(sql));
    };
    const CodegenWarning with{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                              "namespace sqlite_orm::literals` scope for `_ctealias`"};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__id = colalias_a{};\n"
                               "constexpr auto c__a = colalias_b{};\n"
                               "constexpr auto c__b = colalias_c{};\n"
                               "constexpr auto c__id_1 = colalias_d{};\n";
    const auto twoStars = generated("WITH c AS (SELECT t.*, u.*, NULL AS v FROM t JOIN u ON u.id = t.a UNION ALL "
                                    "SELECT 1, 2, 'b', 3, 4, 'y', 'q') SELECT v, y FROM c ORDER BY y;");
    REQUIRE(twoStars.code ==
            prefix +
                "constexpr auto c__x = colalias_e{};\n"
                "constexpr auto c__y = colalias_f{};\n"
                "constexpr auto c__v = colalias_g{};\n"
                "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"id:1\", \"x\", \"y\", \"v\").as("
                "union_all(select(columns(&T::id >>= c__id, &T::a >>= c__a, &T::b >>= c__b, &U::id >>= c__id_1, "
                "&U::x >>= c__x, &U::y >>= c__y, std::optional<std::string>() >>= c__v), join<U>(on(c(&U::id) == "
                "&T::a))), select(columns(c(1) + 0, c(2) + 0, c(\"b\") || \"\", c(3) + 0, c(4) + 0, c(\"y\") || \"\", "
                "\"q\")))), select(columns(column<cte_0>(c__v), column<cte_0>(c__y)), "
                "order_by(column<cte_0>(c__y))));");
    REQUIRE(twoStars.warnings == std::vector<CodegenWarning>{with});
    const auto sameStarTwice = generated("WITH c AS (SELECT t.*, t.*, NULL AS v FROM t) SELECT v FROM c;");
    REQUIRE(sameStarTwice.code ==
            prefix + "constexpr auto c__a_1 = colalias_e{};\n"
                     "constexpr auto c__b_1 = colalias_f{};\n"
                     "constexpr auto c__v = colalias_g{};\n"
                     "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"id:1\", \"a:1\", \"b:1\", \"v\").as("
                     "select(columns(&T::id >>= c__id, &T::a >>= c__a, &T::b >>= c__b, &T::id >>= c__id_1, &T::a >>= "
                     "c__a_1, &T::b >>= c__b_1, nullptr >>= c__v))), select(column<cte_0>(c__v)));");
    REQUIRE(sameStarTwice.warnings == std::vector<CodegenWarning>{with});
    // The `id` read is the first one, the column of `t`, as SQLite reads it.
    const auto aliasedAsStarColumn =
        generated("WITH c AS (SELECT t.*, a + 1 AS id FROM t UNION ALL SELECT 9, 9, 'z', 10) SELECT id FROM c;");
    REQUIRE(aliasedAsStarColumn.code ==
            prefix + "auto rows = storage.with(cte<cte_0>(\"id\", \"a\", \"b\", \"id:1\").as(union_all(select(columns("
                     "&T::id >>= c__id, &T::a >>= c__a, &T::b >>= c__b, c(&T::a) + 1 >>= c__id_1)), select(columns("
                     "c(9) + 0, c(9) + 0, c(\"z\") || \"\", 10)))), select(column<cte_0>(c__id)));");
    REQUIRE(aliasedAsStarColumn.warnings == std::vector<CodegenWarning>{with});
}

// SQLite renames a name a column of a CTE repeats whether or not the SQL wrote the column list, and a
// name `AS` gives as well: `SELECT t.id, u.x + 1 AS id` carries `id` and `id:1`, `t.id, u.id, 5 AS
// "id:1"` carries `id`, `id:1` and `id:2`, `d(p, p)` carries `p` and `p:1`. A list built of the names
// of the columns, or written so, declared one column alias twice and did not compile (card 752,
// runtime cases in codegen_tests_runtime_values.cpp).
TEST_CASE("codegen: WITH - a column list repeating a name is renamed the way SQLite renames it") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                               "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    const CodegenWarning with{"WITH: requires SQLite ≥ 3.8.3, sqlite_orm built with SQLITE_ORM_WITH_CTE, and `using "
                              "namespace sqlite_orm::literals` scope for `_ctealias`"};
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const auto aliasedExpression = generateLastOfBatch(
        schema + "WITH d AS (SELECT t.id, u.x + 1 AS id FROM t LEFT JOIN u ON u.id = t.a) SELECT id, \"id:1\" FROM d;");
    REQUIRE(aliasedExpression.code ==
            prefix + "constexpr auto d__id = colalias_a{};\n"
                     "constexpr auto d__id_1 = colalias_b{};\n"
                     "auto rows = storage.with(cte<cte_0>(\"id\", \"id:1\").as(select(columns(&T::id >>= d__id, "
                     "c(&U::x) + 1 >>= d__id_1), left_join<U>(on(c(&U::id) == &T::a)))), "
                     "select(columns(column<cte_0>(d__id), as_optional(column<cte_0>(d__id_1)))));");
    REQUIRE(aliasedExpression.warnings == std::vector<CodegenWarning>{with});
    const auto aliasedRenamedName = generateLastOfBatch(
        schema + "WITH d AS (SELECT t.id, u.id, 5 AS \"id:1\" FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d;");
    REQUIRE(aliasedRenamedName.code ==
            prefix + "constexpr auto d__id = colalias_a{};\n"
                     "constexpr auto d__id_1 = colalias_b{};\n"
                     "constexpr auto d__id_2 = colalias_c{};\n"
                     "auto rows = storage.with(cte<cte_0>(\"id\", \"id:1\", \"id:2\").as(select(columns(&T::id >>= "
                     "d__id, &U::id >>= d__id_1, 5 >>= d__id_2), left_join<U>(on(c(&U::id) == &T::a)))), "
                     "select(asterisk<cte_0>()));");
    REQUIRE(aliasedRenamedName.warnings == std::vector<CodegenWarning>{with});
    const auto writtenList = generateLastOfBatch(
        schema + "WITH d(p, p) AS (SELECT t.id, u.id FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d;");
    REQUIRE(writtenList.code == prefix + "constexpr auto d__p = colalias_a{};\n"
                                         "constexpr auto d__p_1 = colalias_b{};\n"
                                         "auto rows = storage.with(cte<cte_0>(\"p\", \"p:1\").as(select(columns(&T::id "
                                         ">>= d__p, &U::id >>= d__p_1), left_join<U>(on(c(&U::id) == &T::a)))), "
                                         "select(asterisk<cte_0>()));");
    REQUIRE(writtenList.warnings == std::vector<CodegenWarning>{with});
}
