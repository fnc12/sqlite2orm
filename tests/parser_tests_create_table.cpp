#include "parser_tests_common.hpp"
using namespace sqlite2orm::parser_test_helpers;

TEST_CASE("parser: CREATE TABLE - basic") {
    auto parseResult = parse("CREATE TABLE users (id INTEGER, name TEXT)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("users", {ColumnDef{"id", "INTEGER"}, ColumnDef{"name", "TEXT"}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE IF NOT EXISTS") {
    auto parseResult = parse("CREATE TABLE IF NOT EXISTS users (id INTEGER)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("users", {ColumnDef{"id", "INTEGER"}}, true, {}));
}

TEST_CASE("parser: CREATE TABLE - multi-word type") {
    auto parseResult = parse("CREATE TABLE t (x UNSIGNED BIG INT)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"x", "UNSIGNED BIG INT"}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - type with size") {
    auto parseResult = parse("CREATE TABLE t (name VARCHAR(255))");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"name", "VARCHAR(255)"}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - type with precision") {
    auto parseResult = parse("CREATE TABLE t (price DECIMAL(10, 2))");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"price", "DECIMAL(10, 2)"}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - no type") {
    auto parseResult = parse("CREATE TABLE t (x)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {ColumnDef{"x", ""}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - many columns") {
    auto parseResult = parse("CREATE TABLE users (id INTEGER, name TEXT, email TEXT, age INTEGER)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("users",
                                                                         {ColumnDef{"id", "INTEGER"},
                                                                          ColumnDef{"name", "TEXT"},
                                                                          ColumnDef{"email", "TEXT"},
                                                                          ColumnDef{"age", "INTEGER"}},
                                                                         false,
                                                                         {}));
}

TEST_CASE("parser: CREATE TABLE - schema prefix ignored") {
    auto parseResult = parse("CREATE TABLE main.users (id INTEGER)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("users", {ColumnDef{"id", "INTEGER"}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - semicolon allowed") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER);");
    REQUIRE(parseResult);
}

TEST_CASE("parser: CREATE TABLE - PRIMARY KEY") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER", true, false, false}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - PRIMARY KEY AUTOINCREMENT") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER", true, true, false}}, false, {}));
}

// The direction of a column-level PRIMARY KEY is kept, because it is what tells an
// `INTEGER PRIMARY KEY` — the rowid alias — from an `INTEGER PRIMARY KEY DESC`, which is an
// ordinary column with an index over it.
TEST_CASE("parser: CREATE TABLE - PRIMARY KEY DESC") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY DESC)");
    REQUIRE(parseResult);
    ColumnDef idColumn;
    idColumn.name = "id";
    idColumn.typeName = "INTEGER";
    idColumn.primaryKey = true;
    idColumn.primaryKeySortDirection = SortDirection::desc;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(idColumn)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - PRIMARY KEY ASC") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY ASC)");
    REQUIRE(parseResult);
    ColumnDef idColumn;
    idColumn.name = "id";
    idColumn.typeName = "INTEGER";
    idColumn.primaryKey = true;
    idColumn.primaryKeySortDirection = SortDirection::asc;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(idColumn)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - NOT NULL") {
    auto parseResult = parse("CREATE TABLE t (name TEXT NOT NULL)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"name", "TEXT", false, false, true}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - mixed constraints") {
    auto parseResult = parse("CREATE TABLE users ("
                             "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                             "name TEXT NOT NULL, "
                             "email TEXT)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("users",
                            {
                                ColumnDef{"id", "INTEGER", true, true, false},
                                ColumnDef{"name", "TEXT", false, false, true},
                                ColumnDef{"email", "TEXT", false, false, false},
                            },
                            false,
                            {}));
}

TEST_CASE("parser: CREATE TABLE - PRIMARY KEY with conflict clause") {
    auto action = GENERATE(std::pair{"ROLLBACK", ConflictClause::rollback},
                           std::pair{"ABORT", ConflictClause::abort},
                           std::pair{"FAIL", ConflictClause::fail},
                           std::pair{"IGNORE", ConflictClause::ignore},
                           std::pair{"REPLACE", ConflictClause::replace});
    auto sql = "CREATE TABLE t (id INTEGER PRIMARY KEY ON CONFLICT " + std::string(action.first) + ")";
    auto parseResult = parse(sql);
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER", true, false, false, action.second}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - PRIMARY KEY conflict clause + AUTOINCREMENT") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY ON CONFLICT REPLACE AUTOINCREMENT)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER", true, true, false, ConflictClause::replace}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - NOT NULL with conflict clause") {
    auto parseResult = parse("CREATE TABLE t (name TEXT NOT NULL ON CONFLICT ABORT)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"name", "TEXT", false, false, true}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - CONSTRAINT name prefix") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER CONSTRAINT pk PRIMARY KEY)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER", true, false, false}}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT integer") {
    auto parseResult = parse("CREATE TABLE t (x INTEGER DEFAULT 42)");
    REQUIRE(
        requireNode<CreateTableNode>(parseResult) ==
        CreateTableNode("t", {columnWithDefault("x", "INTEGER", makeSharedNode<IntegerLiteralNode>("42"))}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT string") {
    auto parseResult = parse("CREATE TABLE t (x TEXT DEFAULT 'hello')");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t",
                            {columnWithDefault("x", "TEXT", makeSharedNode<StringLiteralNode>("'hello'"))},
                            false,
                            {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT negative number") {
    auto parseResult = parse("CREATE TABLE t (x INTEGER DEFAULT -1)");
    auto expected =
        std::make_shared<UnaryOperatorNode>(UnaryOperator::minus, makeNode<IntegerLiteralNode>("1"), SourceLocation{});
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {columnWithDefault("x", "INTEGER", std::move(expected))}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT real") {
    auto parseResult = parse("CREATE TABLE t (x REAL DEFAULT 3.14)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {columnWithDefault("x", "REAL", makeSharedNode<RealLiteralNode>("3.14"))}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT TRUE") {
    auto parseResult = parse("CREATE TABLE t (x INTEGER DEFAULT TRUE)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t",
                            {columnWithDefault("x", "INTEGER", makeSharedNode<BoolLiteralNode>(true, "TRUE"))},
                            false,
                            {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT NULL") {
    auto parseResult = parse("CREATE TABLE t (x TEXT DEFAULT NULL)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {columnWithDefault("x", "TEXT", makeSharedNode<NullLiteralNode>())}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT expression") {
    auto parseResult = parse("CREATE TABLE t (x TEXT DEFAULT (date('now')))");
    auto dateCall = std::make_shared<FunctionCallNode>(
        "date",
        [] {
            std::vector<AstNodePointer> args;
            args.push_back(std::make_unique<StringLiteralNode>("'now'", SourceLocation{}));
            return args;
        }(),
        false,
        false,
        SourceLocation{});
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {columnWithDefault("x", "TEXT", std::move(dateCall))}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - DEFAULT with other constraints") {
    auto parseResult = parse("CREATE TABLE t (x INTEGER NOT NULL DEFAULT 0)");
    ColumnDef expected;
    expected.name = "x";
    expected.typeName = "INTEGER";
    expected.notNull = true;
    expected.defaultValue = makeSharedNode<IntegerLiteralNode>("0");
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - UNIQUE") {
    auto parseResult = parse("CREATE TABLE t (email TEXT UNIQUE)");
    ColumnDef expected;
    expected.name = "email";
    expected.typeName = "TEXT";
    expected.unique = true;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - UNIQUE with conflict clause") {
    auto parseResult = parse("CREATE TABLE t (email TEXT UNIQUE ON CONFLICT IGNORE)");
    ColumnDef expected;
    expected.name = "email";
    expected.typeName = "TEXT";
    expected.unique = true;
    expected.uniqueConflict = ConflictClause::ignore;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - CHECK constraint") {
    auto parseResult = parse("CREATE TABLE t (age INTEGER CHECK(age > 0))");
    ColumnDef expected;
    expected.name = "age";
    expected.typeName = "INTEGER";
    expected.checkExpressions.push_back(makeSharedNode<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                           makeNode<ColumnRefNode>("age"),
                                                                           makeNode<IntegerLiteralNode>("0")));
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - CHECK with complex expression") {
    auto parseResult = parse("CREATE TABLE t (x INTEGER CHECK(x >= 0 AND x <= 100))");
    ColumnDef expected;
    expected.name = "x";
    expected.typeName = "INTEGER";
    auto lhs = std::make_unique<BinaryOperatorNode>(BinaryOperator::greaterOrEqual,
                                                    makeNode<ColumnRefNode>("x"),
                                                    makeNode<IntegerLiteralNode>("0"),
                                                    SourceLocation{});
    auto rhs = std::make_unique<BinaryOperatorNode>(BinaryOperator::lessOrEqual,
                                                    makeNode<ColumnRefNode>("x"),
                                                    makeNode<IntegerLiteralNode>("100"),
                                                    SourceLocation{});
    expected.checkExpressions.push_back(std::make_shared<BinaryOperatorNode>(BinaryOperator::logicalAnd,
                                                                             std::move(lhs),
                                                                             std::move(rhs),
                                                                             SourceLocation{}));
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - CHECK with function") {
    auto parseResult = parse("CREATE TABLE t (name TEXT CHECK(length(name) > 0))");
    ColumnDef expected;
    expected.name = "name";
    expected.typeName = "TEXT";
    auto lengthCall = std::make_unique<FunctionCallNode>(
        "length",
        [] {
            std::vector<AstNodePointer> args;
            args.push_back(std::make_unique<ColumnRefNode>("name", SourceLocation{}));
            return args;
        }(),
        false,
        false,
        SourceLocation{});
    expected.checkExpressions.push_back(std::make_shared<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                             std::move(lengthCall),
                                                                             makeNode<IntegerLiteralNode>("0"),
                                                                             SourceLocation{}));
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

// SQLite enforces every CHECK a column spells: with `a CHECK(a > 0) CHECK(a < 10)`, sqlite3 3.51.0
// refuses -1 with "CHECK constraint failed: a > 0" and 20 with "CHECK constraint failed: a < 10".
TEST_CASE("parser: CREATE TABLE - several CHECKs on one column are all kept in source order") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER CHECK(a > 0) CHECK(a < 10))");
    ColumnDef expected;
    expected.name = "a";
    expected.typeName = "INTEGER";
    expected.checkExpressions.push_back(makeSharedNode<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                           makeNode<ColumnRefNode>("a"),
                                                                           makeNode<IntegerLiteralNode>("0")));
    expected.checkExpressions.push_back(makeSharedNode<BinaryOperatorNode>(BinaryOperator::lessThan,
                                                                           makeNode<ColumnRefNode>("a"),
                                                                           makeNode<IntegerLiteralNode>("10")));
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

// A repeated DEFAULT or COLLATE is not accumulated: the last one wins. sqlite3 3.51.0 stores 2 for
// `a DEFAULT 1 DEFAULT 2`, and `a TEXT COLLATE BINARY COLLATE NOCASE` matches 'A' = 'a'.
TEST_CASE("parser: CREATE TABLE - a repeated DEFAULT or COLLATE keeps the last one") {
    auto parseResult = parse("CREATE TABLE t (a TEXT DEFAULT 1 COLLATE BINARY DEFAULT 2 COLLATE NOCASE)");
    ColumnDef expected;
    expected.name = "a";
    expected.typeName = "TEXT";
    expected.defaultValue = makeSharedNode<IntegerLiteralNode>("2");
    expected.collation = "NOCASE";
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - COLLATE NOCASE") {
    auto parseResult = parse("CREATE TABLE t (name TEXT COLLATE NOCASE)");
    ColumnDef expected;
    expected.name = "name";
    expected.typeName = "TEXT";
    expected.collation = "NOCASE";
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - COLLATE BINARY") {
    auto parseResult = parse("CREATE TABLE t (name TEXT COLLATE BINARY)");
    ColumnDef expected;
    expected.name = "name";
    expected.typeName = "TEXT";
    expected.collation = "BINARY";
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - COLLATE RTRIM") {
    auto parseResult = parse("CREATE TABLE t (name TEXT COLLATE RTRIM)");
    ColumnDef expected;
    expected.name = "name";
    expected.typeName = "TEXT";
    expected.collation = "RTRIM";
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - CHECK + COLLATE + NOT NULL combined") {
    auto parseResult = parse("CREATE TABLE t (name TEXT NOT NULL CHECK(length(name) > 0) COLLATE NOCASE)");
    ColumnDef expected;
    expected.name = "name";
    expected.typeName = "TEXT";
    expected.notNull = true;
    auto lengthCall = std::make_unique<FunctionCallNode>(
        "length",
        [] {
            std::vector<AstNodePointer> args;
            args.push_back(std::make_unique<ColumnRefNode>("name", SourceLocation{}));
            return args;
        }(),
        false,
        false,
        SourceLocation{});
    expected.checkExpressions.push_back(std::make_shared<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                             std::move(lengthCall),
                                                                             makeNode<IntegerLiteralNode>("0"),
                                                                             SourceLocation{}));
    expected.collation = "NOCASE";
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("t", {std::move(expected)}, false, {}));
}

// sqlite3 3.51.0 lists two foreign keys for `a REFERENCES p(x) REFERENCES q(y)`.
TEST_CASE("parser: CREATE TABLE - several REFERENCES on one column are all kept in source order") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) REFERENCES admins(id) ON DELETE "
                             "CASCADE)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(ForeignKeyClause{"users", "id"});
    expected.foreignKeys.push_back(ForeignKeyClause{"admins", "id", ForeignKeyAction::cascade, ForeignKeyAction::none});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES simple") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id))");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(ForeignKeyClause{"users", "id"});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES without column") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(ForeignKeyClause{"users", ""});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES ON DELETE CASCADE") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON DELETE CASCADE)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(ForeignKeyClause{"users", "id", ForeignKeyAction::cascade, ForeignKeyAction::none});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES ON UPDATE SET NULL") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON UPDATE SET NULL)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(ForeignKeyClause{"users", "id", ForeignKeyAction::none, ForeignKeyAction::setNull});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES both actions") {
    auto parseResult =
        parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON DELETE CASCADE ON UPDATE SET DEFAULT)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(
        ForeignKeyClause{"users", "id", ForeignKeyAction::cascade, ForeignKeyAction::setDefault});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES NO ACTION") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON DELETE NO ACTION)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(ForeignKeyClause{"users", "id", ForeignKeyAction::noAction, ForeignKeyAction::none});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - REFERENCES RESTRICT") {
    auto parseResult = parse("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON DELETE RESTRICT)");
    ColumnDef expected;
    expected.name = "user_id";
    expected.typeName = "INTEGER";
    expected.foreignKeys.push_back(
        ForeignKeyClause{"users", "id", ForeignKeyAction::restrict_, ForeignKeyAction::none});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == CreateTableNode("posts", {std::move(expected)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - table-level FOREIGN KEY") {
    auto parseResult = parse("CREATE TABLE posts ("
                             "id INTEGER PRIMARY KEY, "
                             "user_id INTEGER, "
                             "FOREIGN KEY(user_id) REFERENCES users(id))");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("posts",
                            {ColumnDef{"id", "INTEGER", true}, ColumnDef{"user_id", "INTEGER"}},
                            {TableForeignKey{"user_id", ForeignKeyClause{"users", "id"}}},
                            false,
                            {}));
}

TEST_CASE("parser: CREATE TABLE - table-level FOREIGN KEY with actions") {
    auto parseResult = parse("CREATE TABLE posts ("
                             "id INTEGER PRIMARY KEY, "
                             "user_id INTEGER, "
                             "FOREIGN KEY(user_id) REFERENCES users(id) ON DELETE CASCADE ON UPDATE SET NULL)");
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("posts",
                            {ColumnDef{"id", "INTEGER", true}, ColumnDef{"user_id", "INTEGER"}},
                            {TableForeignKey{
                                "user_id",
                                ForeignKeyClause{"users", "id", ForeignKeyAction::cascade, ForeignKeyAction::setNull}}},
                            false,
                            {}));
}

// --- GENERATED ---

TEST_CASE("parser: CREATE TABLE - GENERATED ALWAYS AS STORED") {
    auto parseResult = parse("CREATE TABLE products (id INTEGER, full_name TEXT GENERATED ALWAYS AS (first_name || ' ' "
                             "|| last_name) STORED)");
    REQUIRE(parseResult);
    ColumnDef generated;
    generated.name = "full_name";
    generated.typeName = "TEXT";
    generated.generatedAlways = true;
    generated.generatedStorage = ColumnDef::GeneratedStorage::stored;
    generated.generatedExpression =
        makeSharedNode<BinaryOperatorNode>(BinaryOperator::concatenate,
                                           makeNode<BinaryOperatorNode>(BinaryOperator::concatenate,
                                                                        makeNode<ColumnRefNode>("first_name"),
                                                                        makeNode<StringLiteralNode>("' '")),
                                           makeNode<ColumnRefNode>("last_name"));
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("products", {ColumnDef{"id", "INTEGER"}, std::move(generated)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - AS VIRTUAL shorthand") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, v TEXT AS (id + 1) VIRTUAL)");
    REQUIRE(parseResult);
    ColumnDef generated;
    generated.name = "v";
    generated.typeName = "TEXT";
    generated.generatedAlways = false;
    generated.generatedStorage = ColumnDef::GeneratedStorage::virtual_;
    generated.generatedExpression = makeSharedNode<BinaryOperatorNode>(BinaryOperator::add,
                                                                       makeNode<ColumnRefNode>("id"),
                                                                       makeNode<IntegerLiteralNode>("1"));
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER"}, std::move(generated)}, false, {}));
}

TEST_CASE("parser: CREATE TABLE - GENERATED ALWAYS AS no storage") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, v TEXT GENERATED ALWAYS AS (id * 2))");
    REQUIRE(parseResult);
    ColumnDef generated;
    generated.name = "v";
    generated.typeName = "TEXT";
    generated.generatedAlways = true;
    generated.generatedStorage = ColumnDef::GeneratedStorage::none;
    generated.generatedExpression = makeSharedNode<BinaryOperatorNode>(BinaryOperator::multiply,
                                                                       makeNode<ColumnRefNode>("id"),
                                                                       makeNode<IntegerLiteralNode>("2"));
    REQUIRE(requireNode<CreateTableNode>(parseResult) ==
            CreateTableNode("t", {ColumnDef{"id", "INTEGER"}, std::move(generated)}, false, {}));
}

// --- Table-level PRIMARY KEY ---

TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a, b))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "TEXT"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a"}, KeyColumn{"b"}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY single column") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, PRIMARY KEY (id))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"id", "INTEGER"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"id"}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// SQLite spells a table-level key with the same `indexed-column` production `CREATE INDEX` uses,
// so a name there can carry a collation and a direction. Unlike a DESC on the column itself, none
// of that takes the rowid alias away: sqlite3 3.51.0 answers `PRAGMA table_info` with `notnull = 0`
// for the `id` of `CREATE TABLE t (id INTEGER, PRIMARY KEY(id DESC))` and fills an inserted NULL in
// with the next rowid.
TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY with a direction") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a DESC, b ASC))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "TEXT"}}, false, {});
    expected.primaryKeys = {
        TablePrimaryKey{{KeyColumn{"a", "", SortDirection::desc}, KeyColumn{"b", "", SortDirection::asc}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY with a collation and a direction") {
    auto parseResult = parse("CREATE TABLE t (a TEXT, PRIMARY KEY (a COLLATE NOCASE DESC))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "TEXT"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a", "NOCASE", SortDirection::desc}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// sqlite3 takes the collation repeated and keeps the last one: `PRAGMA index_xinfo` reports BINARY
// for the key below.
TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY with a repeated collation keeps the last one") {
    auto parseResult =
        parse("CREATE TABLE t (a TEXT, PRIMARY KEY (a COLLATE NOCASE COLLATE RTRIM COLLATE BINARY DESC))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "TEXT"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a", "BINARY", SortDirection::desc}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// A repeated collation is still bound to come before the direction: sqlite3 answers this one with
// `near "COLLATE": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level PRIMARY KEY with a second COLLATE after the direction") {
    auto parseResult = parse("CREATE TABLE t (a TEXT, PRIMARY KEY (a COLLATE NOCASE DESC COLLATE BINARY))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: COLLATE");
}

// sqlite3: `near ")": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level PRIMARY KEY with a COLLATE missing its name") {
    auto parseResult = parse("CREATE TABLE t (a TEXT, PRIMARY KEY (a COLLATE NOCASE COLLATE))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: )");
}

// The two parts come in that order and no other: sqlite3 answers the swapped spelling with
// `near "COLLATE": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level PRIMARY KEY with COLLATE after the direction") {
    auto parseResult = parse("CREATE TABLE t (a TEXT, PRIMARY KEY (a DESC COLLATE NOCASE))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: COLLATE");
}

// A key names columns, not expressions — sqlite3 refuses this one with `expressions prohibited in
// PRIMARY KEY and UNIQUE constraints`.
TEST_CASE("parser: CREATE TABLE - error on an expression in a table-level PRIMARY KEY") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, PRIMARY KEY (1))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: 1");
}

// The column list is not optional either: `PRIMARY KEY` with nothing behind it used to be read as
// a key over no columns, where sqlite3 answers `near ")": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level PRIMARY KEY with no columns") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, PRIMARY KEY)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: )");
}

TEST_CASE("parser: CREATE TABLE - error on a table-level UNIQUE with no columns") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, UNIQUE)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: )");
}

// --- Table-level UNIQUE ---

TEST_CASE("parser: CREATE TABLE - table-level UNIQUE") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b TEXT, UNIQUE (a, b))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "TEXT"}}, false, {});
    expected.uniques = {TableUnique{{KeyColumn{"a"}, KeyColumn{"b"}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level UNIQUE with a collation and a direction") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b TEXT, UNIQUE (a DESC, b COLLATE NOCASE))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "TEXT"}}, false, {});
    expected.uniques = {TableUnique{{KeyColumn{"a", "", SortDirection::desc}, KeyColumn{"b", "NOCASE"}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level UNIQUE with a repeated collation keeps the last one") {
    auto parseResult = parse("CREATE TABLE t (a TEXT, b INTEGER, UNIQUE (a COLLATE NOCASE COLLATE BINARY ASC, b))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "TEXT"}, ColumnDef{"b", "INTEGER"}}, false, {});
    expected.uniques = {TableUnique{{KeyColumn{"a", "BINARY", SortDirection::asc}, KeyColumn{"b"}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// --- Table-level key with a conflict clause ---

// sqlite3 3.51.0 takes `ON CONFLICT <algorithm>` after the column list of either key.
TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY with ON CONFLICT") {
    auto parseResult = parse("CREATE TABLE t (a INT, PRIMARY KEY (a) ON CONFLICT REPLACE)");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INT"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a"}}, ConflictClause::replace}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level UNIQUE with ON CONFLICT") {
    auto parseResult = parse("CREATE TABLE t (a INT, b TEXT, UNIQUE (a, b) ON CONFLICT IGNORE)");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INT"}, ColumnDef{"b", "TEXT"}}, false, {});
    expected.uniques = {TableUnique{{KeyColumn{"a"}, KeyColumn{"b"}}, ConflictClause::ignore}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level key takes every ON CONFLICT algorithm") {
    const std::vector<std::pair<std::string_view, ConflictClause>> algorithms = {
        {"ROLLBACK", ConflictClause::rollback},
        {"ABORT", ConflictClause::abort},
        {"FAIL", ConflictClause::fail},
        {"IGNORE", ConflictClause::ignore},
        {"REPLACE", ConflictClause::replace},
    };
    for (const auto& [keyword, conflict]: algorithms) {
        auto parseResult = parse("CREATE TABLE t (a INT, PRIMARY KEY (a) ON CONFLICT " + std::string(keyword) +
                                 ", UNIQUE (a) ON CONFLICT " + std::string(keyword) + ")");
        REQUIRE(parseResult);
        CreateTableNode expected("t", {ColumnDef{"a", "INT"}}, false, {});
        expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a"}}, conflict}};
        expected.uniques = {TableUnique{{KeyColumn{"a"}}, conflict}};
        REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
    }
}

// sqlite3: `near ")": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level key with ON and nothing after it") {
    auto parseResult = parse("CREATE TABLE t (a INT, PRIMARY KEY (a) ON)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: )");
}

// sqlite3: `near ")": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level key with ON CONFLICT missing its algorithm") {
    auto parseResult = parse("CREATE TABLE t (a INT, UNIQUE (a) ON CONFLICT)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: )");
}

// sqlite3: `near "BOGUS": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level key with an unknown ON CONFLICT algorithm") {
    auto parseResult = parse("CREATE TABLE t (a INT, PRIMARY KEY (a) ON CONFLICT BOGUS)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: BOGUS");
}

// A table-level key takes one conflict clause: sqlite3 answers a second with `near "ON": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on a table-level key with two ON CONFLICT clauses") {
    auto parseResult = parse("CREATE TABLE t (a INT, UNIQUE (a) ON CONFLICT REPLACE ON CONFLICT IGNORE)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: ON");
}

// --- Table-level key with AUTOINCREMENT ---

// sqlite3 3.51.0 takes AUTOINCREMENT inside the parentheses of a table-level PRIMARY KEY, after the
// last column and its spelling: `PRIMARY KEY(id DESC AUTOINCREMENT)` is a rowid alias counted by
// `sqlite_sequence`. Whether the key it ends up on may carry it is the validator's to say.
TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY with AUTOINCREMENT") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"id", "INTEGER"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"id"}}, ConflictClause::none, true}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY with a spelled column, AUTOINCREMENT and ON CONFLICT") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, PRIMARY KEY (id COLLATE NOCASE DESC AUTOINCREMENT) "
                             "ON CONFLICT REPLACE)");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"id", "INTEGER"}}, false, {});
    expected.primaryKeys = {
        TablePrimaryKey{{KeyColumn{"id", "NOCASE", SortDirection::desc}}, ConflictClause::replace, true}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// sqlite3 parses AUTOINCREMENT after a key of several columns and refuses it later, by type.
TEST_CASE("parser: CREATE TABLE - table-level PRIMARY KEY of two columns with AUTOINCREMENT") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a, b AUTOINCREMENT))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "INTEGER"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a"}, KeyColumn{"b"}}, ConflictClause::none, true}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// sqlite3: `near ",": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on AUTOINCREMENT before the last column of a table-level key") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a AUTOINCREMENT, b))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: ,");
}

// sqlite3: `near "AUTOINCREMENT": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on AUTOINCREMENT after the parentheses of a table-level key") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, PRIMARY KEY (id) AUTOINCREMENT)");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: AUTOINCREMENT");
}

// sqlite3: `near "AUTOINCREMENT": syntax error`.
TEST_CASE("parser: CREATE TABLE - error on AUTOINCREMENT twice in a table-level key") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, PRIMARY KEY (id AUTOINCREMENT AUTOINCREMENT))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: AUTOINCREMENT");
}

// sqlite3: `near "AUTOINCREMENT": syntax error` — a UNIQUE has no place for it.
TEST_CASE("parser: CREATE TABLE - error on AUTOINCREMENT in a table-level UNIQUE") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER, UNIQUE (id AUTOINCREMENT))");
    REQUIRE_FALSE(parseResult);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: AUTOINCREMENT");
}

// --- Table-level CHECK ---

TEST_CASE("parser: CREATE TABLE - table-level CHECK") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b INTEGER, CHECK (a > 0 AND b > 0))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "INTEGER"}}, false, {});
    expected.checks = {TableCheck{
        makeSharedNode<BinaryOperatorNode>(BinaryOperator::logicalAnd,
                                           makeNode<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                        makeNode<ColumnRefNode>("a"),
                                                                        makeNode<IntegerLiteralNode>("0")),
                                           makeNode<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                        makeNode<ColumnRefNode>("b"),
                                                                        makeNode<IntegerLiteralNode>("0")))}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// --- Mixed table-level constraints ---

TEST_CASE("parser: CREATE TABLE - mixed table-level constraints") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b TEXT, c INTEGER, "
                             "PRIMARY KEY (a, b), UNIQUE (b, c), CHECK (a > 0), "
                             "FOREIGN KEY (c) REFERENCES other(id))");
    REQUIRE(parseResult);
    CreateTableNode expected("t",
                             {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "TEXT"}, ColumnDef{"c", "INTEGER"}},
                             {TableForeignKey{"c", ForeignKeyClause{"other", "id"}}},
                             false,
                             {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a"}, KeyColumn{"b"}}}};
    expected.uniques = {TableUnique{{KeyColumn{"b"}, KeyColumn{"c"}}}};
    expected.checks = {TableCheck{makeSharedNode<BinaryOperatorNode>(BinaryOperator::greaterThan,
                                                                     makeNode<ColumnRefNode>("a"),
                                                                     makeNode<IntegerLiteralNode>("0"))}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// --- CONSTRAINT name prefix for table constraints ---

TEST_CASE("parser: CREATE TABLE - CONSTRAINT name prefix for table PK") {
    auto parseResult = parse("CREATE TABLE t (a INTEGER, b INTEGER, CONSTRAINT pk_t PRIMARY KEY (a, b))");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "INTEGER"}, ColumnDef{"b", "INTEGER"}}, false, {});
    expected.primaryKeys = {TablePrimaryKey{{KeyColumn{"a"}, KeyColumn{"b"}}}};
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// --- WITHOUT ROWID ---

TEST_CASE("parser: CREATE TABLE - WITHOUT ROWID") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT NOT NULL) WITHOUT ROWID");
    REQUIRE(parseResult);
    ColumnDef idColumn;
    idColumn.name = "id";
    idColumn.typeName = "INTEGER";
    idColumn.primaryKey = true;
    ColumnDef nameColumn;
    nameColumn.name = "name";
    nameColumn.typeName = "TEXT";
    nameColumn.notNull = true;
    CreateTableNode expected("t", {std::move(idColumn), std::move(nameColumn)}, false, {});
    expected.withoutRowid = true;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - without WITHOUT ROWID") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER)");
    REQUIRE(parseResult);
    REQUIRE(requireNode<CreateTableNode>(parseResult).withoutRowid == false);
}

// --- STRICT ---

TEST_CASE("parser: CREATE TABLE - STRICT") {
    auto parseResult = parse("CREATE TABLE t (a TEXT) STRICT");
    REQUIRE(parseResult);
    CreateTableNode expected("t", {ColumnDef{"a", "TEXT"}}, false, {});
    expected.strict = true;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: CREATE TABLE - WITHOUT ROWID, STRICT") {
    auto parseResult = parse("CREATE TABLE t (a TEXT PRIMARY KEY) WITHOUT ROWID, STRICT");
    REQUIRE(parseResult);
    ColumnDef aCol;
    aCol.name = "a";
    aCol.typeName = "TEXT";
    aCol.primaryKey = true;
    CreateTableNode expected("t", {std::move(aCol)}, false, {});
    expected.withoutRowid = true;
    expected.strict = true;
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

// --- FK DEFERRABLE ---

TEST_CASE("parser: CREATE TABLE - FK DEFERRABLE INITIALLY DEFERRED") {
    auto parseResult =
        parse("CREATE TABLE t (id INT, FOREIGN KEY (id) REFERENCES p(id) DEFERRABLE INITIALLY DEFERRED)");
    REQUIRE(parseResult);
    ForeignKeyClause fk;
    fk.table = "p";
    fk.column = "id";
    fk.deferrability = Deferrability::deferrable;
    fk.initially = InitialConstraintMode::deferred;
    CreateTableNode expected("t", {ColumnDef{"id", "INT"}}, {TableForeignKey{"id", fk}}, false, {});
    REQUIRE(requireNode<CreateTableNode>(parseResult) == expected);
}

TEST_CASE("parser: PRIMARY_KEY typo yields a suggestion") {
    auto parseResult = parse("CREATE TABLE users (id INTEGER PRIMARY_KEY AUTOINCREMENT)");
    REQUIRE(parseResult.astNodePointer == nullptr);
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: PRIMARY_KEY");
    CHECK(parseResult.errors.front().suggestion == "PRIMARY KEY");
}

TEST_CASE("parser: NOT_NULL typo yields a suggestion") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER NOT_NULL)");
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().suggestion == "NOT NULL");
}

TEST_CASE("parser: IF NOT EXIST typo yields a suggestion") {
    auto parseResult = parse("CREATE TABLE if not exist students (id integer primary key)");
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().message == "unexpected token: exist");
    CHECK(parseResult.errors.front().suggestion == "EXISTS");
}

TEST_CASE("parser: valid PRIMARY KEY has no error or suggestion") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)");
    REQUIRE(parseResult.errors.empty());
    REQUIRE(parseResult.astNodePointer != nullptr);
}

TEST_CASE("parser: unrelated unexpected token has no suggestion") {
    auto parseResult = parse("CREATE TABLE t (id INTEGER) @@@");
    REQUIRE(parseResult.errors.size() == 1);
    CHECK(parseResult.errors.front().suggestion.empty());
}
