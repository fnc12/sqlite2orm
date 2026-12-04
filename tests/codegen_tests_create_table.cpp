#include "codegen_tests_common.hpp"
#include "temp_build_dir.hpp"

#include <sqlite2orm/json_emit.h>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace {

    /** What a column declared ANY in a STRICT table is reported as; only the name of it varies. */
    [[nodiscard]] std::string kAnyInStrictWarning(std::string_view columnName) {
        return "column `" + std::string(columnName) +
               "` is declared ANY, which in a STRICT table holds a value of any storage class and stores it as it "
               "came. sqlite_orm has no type that carries a storage class, so the column is mapped to "
               "std::vector<char>, whose extractor reads every one of them rather than zeroing the ones it cannot "
               "use: a stored INTEGER or REAL comes back as the bytes of the text SQLite renders it as — a REAL "
               "keeps 15 significant digits that way, so 1.0/3 reads back as `0.333333333333333` — and a value "
               "written back through the member is stored as a BLOB, whatever it was before";
    }

    /** The same column outside a STRICT table, where ANY is a name SQLite does not know. */
    [[nodiscard]] std::string kAnyOutsideStrictWarning(std::string_view columnName) {
        return "column `" + std::string(columnName) +
               "` is declared ANY, which is a datatype of STRICT tables only: this table is not STRICT, so SQLite "
               "reads ANY as a type name it does not know and gives the column NUMERIC affinity, which is why the "
               "column is mapped to double. Affinity is not a constraint — text NUMERIC affinity cannot convert is "
               "still stored as text, and `'x'` in this column reads back through the member as 0";
    }

    /**
     *  What every report about a key over one column with an integral member ends with: what
     *  `insert()` does to that member, in the database the header was generated from and in one
     *  created from the generated code, where the key is the rowid alias or is not.
     */
    [[nodiscard]] std::string kKeyMemberLeftOutByInsert(std::string_view columnName, bool aliasInCreatedDatabase) {
        const std::string column(columnName);
        return "sqlite_orm takes the column of a key over one column with an integral member for the rowid alias, "
               "so `insert()` leaves the member of '" +
               column +
               "' out of the row it writes: in the database the header was generated from, that INSERT stores what "
               "SQLite gives a column left out — NULL, or the column's DEFAULT — rather than the member's value, or "
               "is refused where SQLite enforces NOT NULL on the column, whether declared or implied by STRICT, " +
               (aliasInCreatedDatabase ? "and in a database created from the generated code it stores the next rowid "
                                         "in '" +
                                             column + "' instead, NOT NULL or not. "
                                       : std::string("and a database created from the generated code answers it the "
                                                     "same way. ")) +
               "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
    }

    /**
     *  What a table-level PRIMARY KEY that names one column twice is reported as, once the
     *  generated key names it once and SQLite reads that single-term key as the rowid alias. Only
     *  the name of the column varies.
     */
    [[nodiscard]] std::string kRepeatedKeyColumnBecomesAliasWarning(std::string_view columnName) {
        return "the table-level PRIMARY KEY names column '" + std::string(columnName) +
               "' more than once, and the generated primary_key() names it once, because that is the one place "
               "the column holds in the key SQLite reports. That makes the generated key a rowid alias, which the "
               "key written here is not: SQLite aliases the rowid onto a column when the key is over a single term "
               "of declared type INTEGER, and this key is written with more terms than one. " +
               kKeyMemberLeftOutByInsert(columnName, true);
    }

    /**
     *  What a key over one column is reported as when the column is declared with a type other
     *  than INTEGER that maps to an integral member: sqlite_orm declares that member INTEGER, and
     *  SQLite aliases the rowid onto such a key exactly then. The name, the declared type and the
     *  member type vary.
     */
    [[nodiscard]] std::string kMappedTypeBecomesAliasWarning(std::string_view columnName,
                                                             std::string_view declaredType,
                                                             std::string_view cppType) {
        const std::string column(columnName);
        return "column '" + column + "' is declared " + std::string(declaredType) +
               " and the generated key is over this column alone, and SQLite makes the column of such a key the "
               "rowid alias only when its declared type is INTEGER exactly, so here it is an ordinary column. The "
               "generated member is " +
               std::string(cppType) +
               ", which sqlite_orm declares INTEGER, so in a database created from the generated code the same key "
               "makes '" +
               column +
               "' the rowid alias, which refuses a value that is not an integer (\"datatype mismatch\") rather than "
               "storing it as it came. " +
               kKeyMemberLeftOutByInsert(columnName, true);
    }

    /**
     *  What a table-level key of a rowid table over one column whose member is not integral is
     *  reported as: `insert()` leaves the member out and compiles, and the row gets NULL or, where
     *  the key is NOT NULL, is refused.
     */
    [[nodiscard]] std::string kTableKeyMemberWarning(std::string_view column, std::string_view cppType, bool refused) {
        const std::string name(column);
        std::string text = "column '" + name +
                           "' is the only column of the generated table-level key. The generated "
                           "member is " +
                           std::string(cppType) +
                           ". sqlite_orm takes the column of a table-level primary_key() over one column of a rowid "
                           "table for one SQLite fills in itself whatever the type of its member, so `insert()` "
                           "leaves the member of '" +
                           name +
                           "' out of the row it writes, and compiles, where a column-level primary_key() over the "
                           "same member does not: in the database the header was generated from and in one created "
                           "from the generated code alike, ";
        text += refused ? "that INSERT is refused from the first row on (\"NOT NULL constraint failed\"): SQLite "
                          "enforces NOT NULL on the key where it is declared or implied by STRICT, and sqlite_orm "
                          "declares it NOT NULL for the member, which is no optional, in the table it creates. "
                        : "that INSERT stores NULL rather than the member's value, and SQLite takes every such row, "
                          "as a key that is no rowid alias holds NULL as often as it is given. ";
        return text + "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as "
                      "given";
    }

    /**
     *  What a key spelled DESC on a column with an integral member is reported as: the column is
     *  no rowid alias in either database, and `insert()` leaves its member out all the same.
     */
    [[nodiscard]] std::string
    kDescKeyMemberLeftOutWarning(std::string_view columnName, std::string_view declaredType, std::string_view cppType) {
        return "column '" + std::string(columnName) + "' is declared " + std::string(declaredType) +
               " and the generated key is over this column alone, spelled DESC on the column, which keeps it an "
               "ordinary column rather than the rowid alias here and in a database created from the generated code "
               "alike. The generated member is " +
               std::string(cppType) + ". " + kKeyMemberLeftOutByInsert(columnName, false);
    }

    /**
     *  What a key over one column with a DEFAULT and a member that is not integral is reported
     *  as: `insert()` leaves the member out, and both databases store the DEFAULT in its place.
     */
    [[nodiscard]] std::string kDefaultKeyMemberLeftOutWarning(std::string_view columnName, std::string_view cppType) {
        const std::string column(columnName);
        return "column '" + column +
               "' declares a DEFAULT and the generated key is over this column alone. The generated member is " +
               std::string(cppType) +
               ". sqlite_orm takes the column of a key over one column with a DEFAULT for one SQLite fills in "
               "itself, so `insert()` leaves the member of '" +
               column +
               "' out of the row it writes: in the database the header was generated from and in one created from "
               "the generated code alike, that INSERT stores the column's DEFAULT rather than the member's value, "
               "and every row after the first that gets the same DEFAULT is refused as a repeat of the key "
               "(\"UNIQUE constraint failed\"). `replace()` and `insert(into<T>(), columns(...), values(...))` "
               "write the member's value as given";
    }

    /**
     *  What a key over one column with a DEFAULT NULL is reported as: `insert()` leaves the member
     *  out, and `whatSqliteDoes` tells what each database makes of the NULL SQLite fills in.
     */
    [[nodiscard]] std::string kNullDefaultKeyMemberLeftOutWarning(std::string_view columnName,
                                                                  std::string_view cppType,
                                                                  std::string_view whatSqliteDoes) {
        const std::string column(columnName);
        return "column '" + column +
               "' declares a DEFAULT and the generated key is over this column alone. The generated member is " +
               std::string(cppType) +
               ". sqlite_orm takes the column of a key over one column with a DEFAULT for one SQLite fills in "
               "itself, so `insert()` leaves the member of '" +
               column + "' out of the row it writes, and the DEFAULT here is NULL: " + std::string(whatSqliteDoes) +
               "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
    }

    /**
     *  What a key over one column with a DEFAULT whose NULL is not told before it runs is reported
     *  as: `insert()` leaves the member out, and `whatSqliteDoesWithNull` tells what each database
     *  makes of the DEFAULT where it gives NULL.
     */
    [[nodiscard]] std::string kDefaultOrNullKeyMemberLeftOutWarning(std::string_view columnName,
                                                                    std::string_view cppType,
                                                                    std::string_view whatSqliteDoesWithNull) {
        const std::string column(columnName);
        return "column '" + column +
               "' declares a DEFAULT and the generated key is over this column alone. The generated member is " +
               std::string(cppType) +
               ". sqlite_orm takes the column of a key over one column with a DEFAULT for one SQLite fills in "
               "itself, so `insert()` leaves the member of '" +
               column +
               "' out of the row it writes: in the database the header was generated from and in one created from "
               "the generated code alike, that INSERT stores what the column's DEFAULT gives rather than the "
               "member's value, which is not told before it runs. A row that gets a value a row before it got is "
               "refused as a repeat of the key (\"UNIQUE constraint failed\"), and where the DEFAULT gives NULL, " +
               std::string(whatSqliteDoesWithNull) +
               "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
    }

    /**
     *  What a column with a DEFAULT in a table-level key over more columns than one is reported
     *  as: `insert()` leaves its member out, and `whatSqliteDoes` tells what each database makes of
     *  the DEFAULT SQLite fills in, preceded by ": " or by the words about a DEFAULT NULL.
     */
    [[nodiscard]] std::string kCompositeKeyDefaultMemberWarning(std::string_view columnName,
                                                                std::string_view cppType,
                                                                std::string_view whatSqliteDoes) {
        const std::string column(columnName);
        return "column '" + column +
               "' declares a DEFAULT and is one of the columns of the generated table-level key. The generated "
               "member is " +
               std::string(cppType) +
               ". sqlite_orm takes every column of a table-level primary_key() that has a DEFAULT for one SQLite "
               "fills in itself, whatever the type of its member and in a rowid table and a WITHOUT ROWID one "
               "alike, so `insert()` leaves the member of '" +
               column + "' out of the row it writes" + std::string(whatSqliteDoes) +
               "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
    }

    /**
     *  What a table-level PRIMARY KEY that spells a column again before the key has named every
     *  column of it is reported as: SQLite leaves the rank the repeat sits at unused, and no
     *  `primary_key(...)` is read back with that gap in it. Only the name of the repeated column
     *  varies.
     */
    [[nodiscard]] std::string kRepeatedKeyColumnLeavesAGapWarning(std::string_view columnName) {
        return "the table-level PRIMARY KEY names column '" + std::string(columnName) +
               "' again before the last column of the key is named for the first time, and no key sqlite_orm can "
               "write is read back as this one. SQLite ranks a key column of a rowid table by the term its name is "
               "first spelled at and leaves the rank the repeat sits at unused — `PRIMARY KEY(a, a, b)` reports 'a' "
               "at rank 1 and 'b' at rank 3, with nothing at rank 2 — while primary_key() ranks its columns by their "
               "place in the list and has no rank to leave out. Naming the repeat there instead is no closer: "
               "sqlite_orm ranks a name written twice by its last place. Either way the mapped key differs from the "
               "stored one by the rank of a column, so `sync_schema()` drops the table and creates it again, losing "
               "every row in it. A key whose repeats all come after the last column it names first, "
               "`PRIMARY KEY(a, b, a)`, and a WITHOUT ROWID table, where SQLite drops the repeat from the key "
               "itself, leave no unused rank and are mapped as stored";
    }

    /**
     *  Builds a storage whose `make_table("t", ...)` takes `tableArguments`, syncs it into a
     *  database file and answers with the `CREATE TABLE` SQLite kept for it — or with what
     *  `sync_schema()` threw instead. What sqlite_orm writes a constraint as is the library's to
     *  decide, so the direction the generator may put in a key is read off the pinned revision
     *  rather than assumed.
     */
    [[nodiscard]] std::string syncedTableSql(std::string_view tableArguments) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "\n"
                   "#include <sqlite3.h>\n"
                   "\n"
                   "#include <iostream>\n"
                   "#include <limits>\n"
                   "#include <string>\n"
                   "#include <system_error>\n"
                   "\n"
                   "struct T {\n"
                   "    int64_t a = 0;\n"
                   "    std::string b;\n"
                   "};\n"
                   "\n"
                   "int main(int argc, char** argv) {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(argv[1], make_table(\"t\",\n        "
                << tableArguments
                << "));\n"
                   "    try {\n"
                   "        storage.sync_schema();\n"
                   "    } catch(const std::system_error& e) {\n"
                   "        std::cout << \"threw \" << e.what() << '\\n';\n"
                   "        return 0;\n"
                   "    }\n"
                   "    sqlite3* db = nullptr;\n"
                   "    sqlite3_open(argv[1], &db);\n"
                   "    sqlite3_stmt* statement = nullptr;\n"
                   "    sqlite3_prepare_v2(db, \"SELECT sql FROM sqlite_master WHERE name = 't'\", -1, &statement, "
                   "nullptr);\n"
                   "    if(sqlite3_step(statement) == SQLITE_ROW) {\n"
                   "        std::cout << reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)) << '\\n';\n"
                   "    }\n"
                   "    sqlite3_finalize(statement);\n"
                   "    sqlite3_close(db);\n"
                   "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("check.cpp", program.str());
        const std::filesystem::path binpath = dir.file("check");
        const std::filesystem::path dbpath = dir.file("check.db");
        const std::filesystem::path outpath = dir.file("check.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << ' ' << dbpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::string outcome;
        {
            std::ifstream out(outpath);
            std::getline(out, outcome);
        }
        if (exitCode != 0) {
            WARN("building the table probe failed (exit " << exitCode
                                                          << "); ensure c++, sqlite_orm headers and libsqlite3 are "
                                                             "usable");
        }
        REQUIRE(exitCode == 0);
        return outcome;
    }

}  // namespace

TEST_CASE("codegen: CREATE TABLE - basic") {
    auto result = generate("CREATE TABLE users (id INTEGER, name TEXT)");
    REQUIRE(result == "struct Users {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"users\",\n"
                      "        make_column(\"id\", &Users::id),\n"
                      "        make_column(\"name\", &Users::name)));");
}

TEST_CASE("codegen: CREATE TABLE - type mapping") {
    auto result = generate("CREATE TABLE t (a INTEGER, b REAL, c TEXT, d BLOB, e BOOLEAN)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<double> b;\n"
                      "    std::optional<std::string> c;\n"
                      "    std::optional<std::vector<char>> d;\n"
                      "    std::optional<bool> e;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        make_column(\"c\", &T::c),\n"
                      "        make_column(\"d\", &T::d),\n"
                      "        make_column(\"e\", &T::e)));");
}

TEST_CASE("codegen: CREATE TABLE - struct name capitalized") {
    auto result = generate("CREATE TABLE products (id INTEGER)");
    REQUIRE(result == "struct Products {\n"
                      "    std::optional<int64_t> id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"products\",\n"
                      "        make_column(\"id\", &Products::id)));");
}

TEST_CASE("codegen: CREATE TABLE - no type defaults to BLOB") {
    auto result = generate("CREATE TABLE t (x)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::vector<char>> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x)));");
}

TEST_CASE("codegen: CREATE TABLE - VARCHAR(255) maps to string") {
    auto result = generate("CREATE TABLE t (name VARCHAR(255))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"name\", &T::name)));");
}

TEST_CASE("codegen: CREATE TABLE - PRIMARY KEY") {
    auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key())));");
}

TEST_CASE("codegen: CREATE TABLE - PRIMARY KEY AUTOINCREMENT") {
    auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().autoincrement())));");
}

TEST_CASE("codegen: CREATE TABLE - NOT NULL removes optional") {
    auto result = generate("CREATE TABLE t (name TEXT NOT NULL)");
    REQUIRE(result == "struct T {\n"
                      "    std::string name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"name\", &T::name)));");
}

TEST_CASE("codegen: CREATE TABLE - NOT NULL int has initializer") {
    auto result = generate("CREATE TABLE t (count INTEGER NOT NULL)");
    REQUIRE(result == "struct T {\n"
                      "    int64_t count = 0;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"count\", &T::count)));");
}

TEST_CASE("codegen: CREATE TABLE - mixed constraints") {
    auto result = generate("CREATE TABLE users ("
                           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                           "name TEXT NOT NULL, "
                           "email TEXT)");
    REQUIRE(result == "struct Users {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::string name;\n"
                      "    std::optional<std::string> email;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"users\",\n"
                      "        make_column(\"id\", &Users::id, primary_key().autoincrement()),\n"
                      "        make_column(\"name\", &Users::name),\n"
                      "        make_column(\"email\", &Users::email)));");
}

TEST_CASE("codegen: CREATE TABLE - PRIMARY KEY ON CONFLICT") {
    auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY ON CONFLICT REPLACE)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().on_conflict_replace())));");
}

TEST_CASE("codegen: CREATE TABLE - PRIMARY KEY ON CONFLICT + AUTOINCREMENT") {
    auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY ON CONFLICT ABORT AUTOINCREMENT)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().on_conflict_abort().autoincrement())));");
}

TEST_CASE("codegen: CREATE TABLE - DEFAULT integer") {
    auto result = generate("CREATE TABLE t (x INTEGER DEFAULT 42)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(42))));");
}

TEST_CASE("codegen: CREATE TABLE - DEFAULT integer with leading zeros") {
    auto result = generate("CREATE TABLE t (x INTEGER DEFAULT 010)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(10))));");
}

// An int64 cannot hold this default, so SQLite keeps the column's default as a REAL: the
// schema `CREATE TABLE t (x INTEGER DEFAULT 99999999999999999999)` round-trips to
// `DEFAULT (1e+20)` and a defaulted row reads back as real 1.0e+20. Checked against sqlite3 3.51.
TEST_CASE("codegen: CREATE TABLE - DEFAULT integer beyond int64") {
    auto result = generate("CREATE TABLE t (x INTEGER DEFAULT 99999999999999999999)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(99999999999999999999.0))));");
}

// A DEFAULT reaches C++ as a literal like any other, so the value C++ has no literal for is
// spelled the same way here: SQLite keeps `DEFAULT 9e999` and hands out an Inf, and the generated
// code says so without a `-Woverflow` on the way. Checked against sqlite3 3.51.
TEST_CASE("codegen: CREATE TABLE - DEFAULT real past the double range") {
    auto result = generate("CREATE TABLE t (x REAL DEFAULT 9e999, y REAL CHECK (y < 1e400))");
    REQUIRE(result ==
            "struct T {\n"
            "    std::optional<double> x;\n"
            "    std::optional<double> y;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"t\",\n"
            "        make_column(\"x\", &T::x, default_value(std::numeric_limits<double>::infinity())),\n"
            "        make_column(\"y\", &T::y, check(c(&T::y) < std::numeric_limits<double>::infinity()))));");
}

// The value travels into the generated code fine — SQLite keeps `DEFAULT 9e999` in the schema it
// hands out, and C++ spells the infinity it stands for — so the clause is generated; what it does
// not survive is the way back. sqlite_orm writes a double into the DDL it creates a schema object
// with through its own serializer, and an infinity comes out of that as `inf`, which SQLite reads
// as a column name rather than as a number: `DEFAULT (inf)` is "default value of column [x] is not
// constant" and a CHECK over it is "no such column: inf". Measured against the pinned sqlite_orm
// and the libsqlite3 3.45.1 the tests link in `codegen: CREATE TABLE - an infinity in a constraint
// is what sync_schema() throws on`, and against sqlite3 3.51.0 by hand.
TEST_CASE("codegen: CREATE TABLE - an infinite DEFAULT and CHECK warn that the schema does not sync") {
    auto result = generateFull("CREATE TABLE t (x REAL DEFAULT 9e999, y REAL CHECK (y < 1e400))");
    REQUIRE(result.code ==
            "struct T {\n"
            "    std::optional<double> x;\n"
            "    std::optional<double> y;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"t\",\n"
            "        make_column(\"x\", &T::x, default_value(std::numeric_limits<double>::infinity())),\n"
            "        make_column(\"y\", &T::y, check(c(&T::y) < std::numeric_limits<double>::infinity()))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'x' uses 9e999, an infinity: sqlite_orm writes an infinity into DDL as "
                 "`inf`, which SQLite reads as a column name rather than as a number, so sync_schema() throws "
                 "instead of creating table t (sqlite_orm writes a DEFAULT in parentheses, and SQLite answers "
                 "DEFAULT (inf) with \"default value of column [x] is not constant\")",
                 SourceLocation{1, 32},
                 5},
                {"the CHECK on column 'y' uses 1e400, an infinity: sqlite_orm writes an infinity into DDL as `inf`, "
                 "which SQLite reads as a column name rather than as a number, so sync_schema() throws instead of "
                 "creating table t (\"no such column: inf\")",
                 SourceLocation{1, 57},
                 5}});
    REQUIRE(result.errors.empty());
}

// The other two clauses of a table that carry an expression. A generated column is refused when the
// CREATE TABLE is read, STORED or VIRTUAL alike, because the name `inf` is resolved there and not
// when a row is written — unlike a hex literal past the int64 range, which only a VIRTUAL one is
// refused for.
TEST_CASE("codegen: CREATE TABLE - an infinity in a generated column and in a table CHECK warns") {
    auto result = generateFull("CREATE TABLE t (x REAL, y REAL AS (x + 9e999) STORED, CHECK (x < 1e309))");
    REQUIRE(result.code ==
            "struct T {\n"
            "    std::optional<double> x;\n"
            "    std::optional<double> y;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"t\",\n"
            "        make_column(\"x\", &T::x),\n"
            "        make_column(\"y\", &T::y, as(c(&T::x) + std::numeric_limits<double>::infinity()).stored()),\n"
            "        check(c(&T::x) < std::numeric_limits<double>::infinity())));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"generated column 'y' uses 9e999, an infinity: sqlite_orm writes an infinity into DDL as `inf`, "
                 "which SQLite reads as a column name rather than as a number, so sync_schema() throws instead of "
                 "creating table t (\"no such column: inf\")",
                 SourceLocation{1, 40},
                 5},
                {"the CHECK constraint uses 1e309, an infinity: sqlite_orm writes an infinity into DDL as `inf`, "
                 "which SQLite reads as a column name rather than as a number, so sync_schema() throws instead of "
                 "creating table t (\"no such column: inf\")",
                 SourceLocation{1, 66},
                 5}});
    REQUIRE(result.errors.empty());
}

// Each clause of the table answers for the infinities written in it and for no others: the second
// column's DEFAULT and the third column's CHECK are both written with a value sqlite_orm carries
// into DDL fine, and only the first column is reported.
TEST_CASE("codegen: CREATE TABLE - a clause without an infinity is not warned about") {
    auto result = generateFull("CREATE TABLE t (a REAL DEFAULT 9e999, b REAL DEFAULT 1.5, c REAL CHECK (c > 0))");
    REQUIRE(result.code ==
            "struct T {\n"
            "    std::optional<double> a;\n"
            "    std::optional<double> b;\n"
            "    std::optional<double> c;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"t\",\n"
            "        make_column(\"a\", &T::a, default_value(std::numeric_limits<double>::infinity())),\n"
            "        make_column(\"b\", &T::b, default_value(1.5)),\n"
            "        make_column(\"c\", &T::c, check(c(&T::c) > 0))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'a' uses 9e999, an infinity: sqlite_orm writes an infinity into DDL as "
                 "`inf`, which SQLite reads as a column name rather than as a number, so sync_schema() throws "
                 "instead of creating table t (sqlite_orm writes a DEFAULT in parentheses, and SQLite answers "
                 "DEFAULT (inf) with \"default value of column [a] is not constant\")",
                 SourceLocation{1, 32},
                 5}});
}

// A table that is not generated has no CREATE TABLE for `sync_schema()` to run, so there is
// nothing for an infinity in one of its clauses to stop — the warning is held back with the
// comments and the placeholders of the clauses around it. SQLite takes this declaration and keeps
// it in sqlite_master (checked on sqlite3 3.51.0); it is the STORED generated column that C++ has
// no literal for, and that is the only word about the table.
TEST_CASE("codegen: CREATE TABLE - an infinity in a table that is not generated is not warned about") {
    auto result = generateFull("CREATE TABLE t (x REAL DEFAULT 9e999, y INTEGER AS (0x10000000000000000) STORED)");
    REQUIRE(result.code == "/* CREATE TABLE t \xe2\x80\x94 not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"STORED generated column 'y' uses 0x10000000000000000, too big for a signed 64-bit integer: SQLite "
                 "stores the table but refuses every row written to it, and C++ has no literal for it, so the table "
                 "is not generated"}});
    REQUIRE(result.errors.empty());
}

// The literal is named the way SQLite spells it, separators gone, and underlined the way it is
// written, separators and all: `9e99_9` is six characters of SQL for the same five-character value.
// A decimal integer far enough past the range runs out of double as well, and is reported by the
// clause it stands in just like a real literal is.
TEST_CASE("codegen: CREATE TABLE - an infinite DEFAULT is named as spelled and underlined as written") {
    auto separated = generateFull("CREATE TABLE t (x REAL DEFAULT 9e99_9)");
    REQUIRE(separated.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'x' uses 9e999, an infinity: sqlite_orm writes an infinity into DDL as "
                 "`inf`, which SQLite reads as a column name rather than as a number, so sync_schema() throws "
                 "instead of creating table t (sqlite_orm writes a DEFAULT in parentheses, and SQLite answers "
                 "DEFAULT (inf) with \"default value of column [x] is not constant\")",
                 SourceLocation{1, 32},
                 6}});

    const std::string integerLiteral = "1" + std::string(309, '0');
    auto integer = generateFull("CREATE TABLE t (x REAL DEFAULT " + integerLiteral + ")");
    REQUIRE(integer.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'x' uses " + integerLiteral +
                     ", an infinity: sqlite_orm writes an infinity into DDL as `inf`, which SQLite reads as a "
                     "column name rather than as a number, so sync_schema() throws instead of creating table t "
                     "(sqlite_orm writes a DEFAULT in parentheses, and SQLite answers DEFAULT (inf) with "
                     "\"default value of column [x] is not constant\")",
                 SourceLocation{1, 32},
                 310}});
}

// A value a query carries is bound, not serialized, so an infinity reaches SQLite there as the
// number it is — `SELECT 9e999` answers Inf — and nothing is warned about. Only the DDL sqlite_orm
// writes a schema object with has to spell the value out.
TEST_CASE("codegen: an infinity in a query is bound and warns about nothing") {
    REQUIRE(generateFull("SELECT 9e999;") ==
            CodeGenResult{"auto rows = storage.select(std::numeric_limits<double>::infinity());"});
    REQUIRE(generateFull("INSERT INTO t (x) VALUES (9e999);") ==
            CodeGenResult{"storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(std::numeric_limits"
                          "<double>::infinity())));"});
    // A query written after a table whose DEFAULT holds an infinity is warned about nothing all
    // the same.
    const CodeGenResult query = generateLastOfBatch("CREATE TABLE t (x REAL DEFAULT 9e999); SELECT x + 9e999 FROM t;");
    REQUIRE(query.code ==
            "auto rows = storage.select(as_optional(c(&T::x) + std::numeric_limits<double>::infinity()));");
    REQUIRE(query.warnings.empty());
}

// SQLite wraps a hex default around inside the int64, so this one is -1, not 18446744073709551615.
TEST_CASE("codegen: CREATE TABLE - DEFAULT hexadecimal past the int64 range") {
    auto result = generate("CREATE TABLE t (x INTEGER DEFAULT 0xFFFFFFFFFFFFFFFF)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(static_cast<int64_t>(0xFFFFFFFFFFFFFFFF)))));");
}

// SQLite raises `hex literal too big` in codeInteger(), when it compiles an expression, and a
// DEFAULT is stored without ever being compiled: `CREATE TABLE weird(x INTEGER DEFAULT
// 0x10000000000000000)` is accepted and kept in sqlite_master, and only `INSERT INTO weird
// DEFAULT VALUES` fails with it. C++ has no literal for the value either, so the column stays and
// the default goes. Checked against sqlite3 3.51.
TEST_CASE("codegen: CREATE TABLE - DEFAULT hex literal too big for an int64") {
    auto result = generateFull("CREATE TABLE weird (x INTEGER DEFAULT 0x10000000000000000)");
    REQUIRE(result.code == "struct Weird {\n"
                           "    std::optional<int64_t> x;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"weird\",\n"
                           "        make_column(\"x\", &Weird::x)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"DEFAULT 0x10000000000000000 on column 'x' is too big for a signed 64-bit integer: SQLite stores it "
                 "but refuses every use of the default, and C++ has no literal for it, so the generated column has no "
                 "default_value()"},
                CodegenWarning{"table weird declares a DEFAULT on column 'x' that the generated code leaves out, and "
                               "sync_schema() tells a column with a default from one without: run against a "
                               "database holding table weird as declared, it drops the table and creates it again "
                               "from the generated code, so sync_schema() loses every row in it and "
                               "sync_schema(true) copies the rows over but leaves the table without that DEFAULT",
                               SourceLocation{1, 1},
                               12}});
    REQUIRE(result.errors.empty());
}

// The literal is just as stored inside a parenthesized DEFAULT expression, and the separators are
// taken out of the diagnostic the way SQLite takes them out of its own.
TEST_CASE("codegen: CREATE TABLE - DEFAULT expression holding a hex literal too big") {
    auto result = generateFull("CREATE TABLE t (x INTEGER DEFAULT (0x1_0000_0000_0000_0000 + 1))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> x;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"x\", &T::x)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"DEFAULT 0x10000000000000000 on column 'x' is too big for a signed 64-bit integer: SQLite stores it "
                 "but refuses every use of the default, and C++ has no literal for it, so the generated column has no "
                 "default_value()"},
                CodegenWarning{"table t declares a DEFAULT on column 'x' that the generated code leaves out, and "
                               "sync_schema() tells a column with a default from one without: run against a "
                               "database holding table t as declared, it drops the table and creates it again "
                               "from the generated code, so sync_schema() loses every row in it and "
                               "sync_schema(true) copies the rows over but leaves the table without that DEFAULT",
                               SourceLocation{1, 1},
                               12}});
    REQUIRE(result.errors.empty());
}

// A CHECK is stored the same way, and SQLite refuses it only once a row goes in.
TEST_CASE("codegen: CREATE TABLE - column CHECK holding a hex literal too big") {
    auto result = generateFull("CREATE TABLE t (x INTEGER CHECK (x <> 0x10000000000000000))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> x;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"x\", &T::x)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CHECK on column 'x' uses 0x10000000000000000, too big for a signed 64-bit integer: SQLite stores it "
                 "but refuses every use of the constraint, and C++ has no literal for it, so the generated column has "
                 "no check()"}});
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: CREATE TABLE - table-level CHECK holding a hex literal too big") {
    auto result = generateFull("CREATE TABLE t (a INTEGER, CHECK (a <> 0x10000000000000000))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"table CHECK uses 0x10000000000000000, too big for a signed 64-bit integer: SQLite stores it but "
                 "refuses every use of the constraint, and C++ has no literal for it, so the generated table has no "
                 "check()"}});
    REQUIRE(result.errors.empty());
}

// Only a STORED generated column is stored text. SQLite compiles it when a row is written, so
// `sqlite3 s.db "CREATE TABLE g(x INTEGER, y AS (x + 0x10000000000000000) STORED)"` succeeds and
// sqlite_master holds the table, while every INSERT into it is `hex literal too big`. C++ has no
// literal for the value, and a column that lost its as(...) would be an ordinary column rather
// than a generated one, so the table is left out whole instead of being reshaped — the statement
// is not an error and the rest of a schema holding it still generates. On its own it generates a
// placeholder comment rather than nothing, the way an unsupported CREATE VIEW does. Checked
// against sqlite3 3.51.
TEST_CASE("codegen: CREATE TABLE - STORED generated column holding a hex literal too big") {
    auto result = generateFull("CREATE TABLE g (x INTEGER, y AS (x + 0x10000000000000000) STORED)");
    REQUIRE(result.code == "/* CREATE TABLE g — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"STORED generated column 'y' uses 0x10000000000000000, too big for a signed 64-bit integer: SQLite "
                 "stores the table but refuses every row written to it, and C++ has no literal for it, so the table "
                 "is not generated"}});
    REQUIRE(result.errors.empty());
}

// The GENERATED ALWAYS spelling of the same column is stored by SQLite just the same.
TEST_CASE("codegen: CREATE TABLE - GENERATED ALWAYS STORED column holding a hex literal too big") {
    auto result =
        generateFull("CREATE TABLE g (x INTEGER, y GENERATED ALWAYS AS (x + 0x1_0000_0000_0000_0000) STORED)");
    REQUIRE(result.code == "/* CREATE TABLE g — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"STORED generated column 'y' uses 0x10000000000000000, too big for a signed 64-bit integer: SQLite "
                 "stores the table but refuses every row written to it, and C++ has no literal for it, so the table "
                 "is not generated"}});
    REQUIRE(result.errors.empty());
}

// A VIRTUAL generated column is the opposite: SQLite compiles it at CREATE TABLE time and refuses
// the statement outright — `Error: stepping, hex literal too big` — so the table never reaches
// sqlite_master and an error here is what matches. The bare `AS (...)` spelling is VIRTUAL too.
TEST_CASE("codegen: CREATE TABLE - VIRTUAL generated column holding a hex literal too big is an error") {
    auto result = generateFull("CREATE TABLE g (x INTEGER, y AS (x + 0x10000000000000000) VIRTUAL)");
    REQUIRE(result.errors == std::vector<std::string>{"hex literal too big: 0x10000000000000000"});
    REQUIRE(result.warnings.empty());

    auto bare = generateFull("CREATE TABLE g (x INTEGER, y AS (x + 0x10000000000000000))");
    REQUIRE(bare.errors == std::vector<std::string>{"hex literal too big: 0x10000000000000000"});
    REQUIRE(bare.warnings.empty());
}

// The boundary is unmoved: 0xFFFFFFFFFFFFFFFF is the largest hex literal SQLite reads, so a STORED
// generated column holding it is generated as it always was.
TEST_CASE("codegen: CREATE TABLE - STORED generated column at the top of the int64 range") {
    auto result = generateFull("CREATE TABLE g (x INTEGER, y AS (x + 0xFFFFFFFFFFFFFFFF) STORED)");
    REQUIRE(result.code ==
            "struct G {\n"
            "    std::optional<int64_t> x;\n"
            "    std::optional<std::vector<char>> y;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"g\",\n"
            "        make_column(\"x\", &G::x),\n"
            "        make_column(\"y\", &G::y, as(c(&G::x) + static_cast<int64_t>(0xFFFFFFFFFFFFFFFF)).stored())));");
    REQUIRE(result.warnings.empty());
    REQUIRE(result.errors.empty());
}

// A BLOB literal is the one value a DDL clause cannot carry: sqlite_orm binds a `std::vector<char>`
// in a query, where every byte travels whole, but writes it into a CREATE TABLE through
// `field_printer<std::vector<char>>`, which streams the bytes themselves inside `x'…'` instead of
// their hex digits. What SQLite is handed is therefore either a blob literal of a different value
// or no token at all — both pinned in
// `codegen: sqlite_orm writes a BLOB in a DDL clause as its bytes rather than as hex` below — so
// the clause is left out instead of writing a schema that cannot be created.
TEST_CASE("codegen: CREATE TABLE - DEFAULT holding a BLOB literal") {
    auto result = generateFull("CREATE TABLE t (a BLOB DEFAULT x'0102')");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::vector<char>> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'a' of table t uses " + kDdlBlobLiteralReason("x'0102'") +
                 ", so the generated column has no default_value()"},
                CodegenWarning{"table t declares a DEFAULT on column 'a' that the generated code leaves out, and "
                               "sync_schema() tells a column with a default from one without: run against a "
                               "database holding table t as declared, it drops the table and creates it again "
                               "from the generated code, so sync_schema() loses every row in it and "
                               "sync_schema(true) copies the rows over but leaves the table without that DEFAULT",
                               SourceLocation{1, 1},
                               12}});
    REQUIRE(result.errors.empty());
}

// An empty blob is the one that survives the printer: it prints nothing, and `x''` is the empty
// blob in SQLite too, so the DEFAULT is generated as it stands.
TEST_CASE("codegen: CREATE TABLE - DEFAULT holding an empty BLOB literal") {
    auto result = generateFull("CREATE TABLE t (a BLOB DEFAULT x'')");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::vector<char>> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, default_value(std::vector<char>{}))));");
    REQUIRE(result.warnings.empty());
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: CREATE TABLE - column CHECK holding a BLOB literal") {
    auto result = generateFull("CREATE TABLE t (a BLOB CHECK (a <> x'0102'))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::vector<char>> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"CHECK on column 'a' uses " + kDdlBlobLiteralReason("x'0102'") +
                                         ", so the generated column has no check()"}});
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: CREATE TABLE - table-level CHECK holding a BLOB literal") {
    auto result = generateFull("CREATE TABLE t (a BLOB, CHECK (a <> x'0102'))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::vector<char>> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{{"table CHECK uses " + kDdlBlobLiteralReason("x'0102'") +
                                                            ", so the generated table has no check()"}});
    REQUIRE(result.errors.empty());
}

// A generated column that lost its `as(...)` would be an ordinary column, which is a table SQLite
// does not have, so the whole table goes — for a VIRTUAL one as much as for a STORED one: which of
// the two it is only says when SQLite compiles the expression, and both are written into the
// schema as text.
TEST_CASE("codegen: CREATE TABLE - STORED generated column holding a BLOB literal") {
    auto result = generateFull("CREATE TABLE t (a BLOB, b AS (a || x'0102') STORED)");
    REQUIRE(result.code == "/* CREATE TABLE t — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"generated column 'b' uses " + kDdlBlobLiteralReason("x'0102'") + ", so the table is not generated"}});
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: CREATE TABLE - VIRTUAL generated column holding a BLOB literal") {
    auto result = generateFull("CREATE TABLE t (a BLOB, b AS (a || x'0102') VIRTUAL)");
    REQUIRE(result.code == "/* CREATE TABLE t — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"generated column 'b' uses " + kDdlBlobLiteralReason("x'0102'") + ", so the table is not generated"}});
    REQUIRE(result.errors.empty());
}

// sync_schema() compares whether a column has a default at all, so a DEFAULT left out is a table it
// drops and creates again over a database holding the table as declared — every row in it gone,
// unless it is called with preserve. That is said once for the table, whatever the clauses were
// left out for and however many literals gave them up; a CHECK left out is not compared and adds
// nothing to it. The sync_schema() outcomes themselves are pinned in tests/schema_pipeline_tests.cpp.
TEST_CASE("codegen: CREATE TABLE - DEFAULTs left out are told about once for the table") {
    auto result =
        generateFull("CREATE TABLE t (a INTEGER DEFAULT 0x10000000000000000, b BLOB DEFAULT (x'01' || x'02'), "
                     "c INTEGER DEFAULT 1, d BLOB CHECK (d <> x'03'))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::vector<char>> b;\n"
                           "    std::optional<int64_t> c;\n"
                           "    std::optional<std::vector<char>> d;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c, default_value(1)),\n"
                           "        make_column(\"d\", &T::d)));");
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            {"DEFAULT 0x10000000000000000 on column 'a' is too big for a signed 64-bit integer: SQLite stores it "
             "but refuses every use of the default, and C++ has no literal for it, so the generated column has no "
             "default_value()"},
            {"the DEFAULT of column 'b' of table t uses " + kDdlBlobLiteralReason("x'01'") +
             ", so the generated column has no default_value()"},
            {"the DEFAULT of column 'b' of table t uses " + kDdlBlobLiteralReason("x'02'") +
             ", so the generated column has no default_value()"},
            {"CHECK on column 'd' uses " + kDdlBlobLiteralReason("x'03'") + ", so the generated column has no check()"},
            CodegenWarning{"table t declares DEFAULTs on columns 'a', 'b' that the generated code leaves out, and "
                           "sync_schema() tells a column with a default from one without: run against a "
                           "database holding table t as declared, it drops the table and creates it again from "
                           "the generated code, so sync_schema() loses every row in it and sync_schema(true) "
                           "copies the rows over but leaves the table without those DEFAULTs",
                           SourceLocation{1, 1},
                           12}});
    REQUIRE(result.errors.empty());
}

// The warning is about the table, so it is anchored at the keywords opening its CREATE TABLE, as
// written and on their own line, rather than at the column the DEFAULT stands on.
TEST_CASE("codegen: CREATE TABLE - a DEFAULT left out is anchored at the opening keywords") {
    auto result = generateFull("CREATE TEMP\nTABLE t (a INTEGER,\n  b BLOB DEFAULT x'0102')");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'b' of table t uses " + kDdlBlobLiteralReason("x'0102'") +
                 ", so the generated column has no default_value()"},
                CodegenWarning{"table t declares a DEFAULT on column 'b' that the generated code leaves out, and "
                               "sync_schema() tells a column with a default from one without: run against a "
                               "database holding table t as declared, it drops the table and creates it again from "
                               "the generated code, so sync_schema() loses every row in it and sync_schema(true) "
                               "copies the rows over but leaves the table without that DEFAULT",
                               SourceLocation{1, 1},
                               11}});
    REQUIRE(result.errors.empty());
}

// A table that is left out has no sync_schema() to drop it, so a DEFAULT left out of it says what
// it is left out for and nothing about the table's rows.
TEST_CASE("codegen: CREATE TABLE - a DEFAULT left out of a table that is not generated") {
    auto result = generateFull("CREATE TABLE t (a BLOB DEFAULT x'0102', b AS (a || x'03') STORED)");
    REQUIRE(result.code == "/* CREATE TABLE t — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"the DEFAULT of column 'a' of table t uses " + kDdlBlobLiteralReason("x'0102'") +
                 ", so the generated column has no default_value()"},
                {"generated column 'b' uses " + kDdlBlobLiteralReason("x'03'") + ", so the table is not generated"}});
    REQUIRE(result.errors.empty());
}

// What the pinned revision does with a blob in a DDL clause, read off it rather than assumed — the
// three outcomes the clause is left out for. `x'4142'` is the two bytes `A` and `B`, which the
// printer streams as the text `AB`: a blob literal SQLite accepts without a word and reads as the
// single byte 0xAB. `x'0102'` is no hex digit at all, and the statement is refused whole
// (`unrecognized token: "x'\x01\x02'"`, which reaches the caller as `SQL logic error`). An empty
// blob prints nothing, and `x''` is the empty blob in SQLite too.
TEST_CASE("codegen: sqlite_orm writes a BLOB in a DDL clause as its bytes rather than as hex") {
    REQUIRE(syncedTableSql("make_column(\"a\", &T::a), make_column(\"b\", &T::b, "
                           "default_value(std::vector<char>{'\\x41', '\\x42'}))") ==
            "CREATE TABLE \"t\" (\"a\" INTEGER NOT NULL, \"b\" TEXT DEFAULT (x'AB') NOT NULL)");
    REQUIRE(syncedTableSql("make_column(\"a\", &T::a), make_column(\"b\", &T::b, "
                           "default_value(std::vector<char>{'\\x01', '\\x02'}))") == "threw SQL logic error");
    REQUIRE(syncedTableSql("make_column(\"a\", &T::a), make_column(\"b\", &T::b, "
                           "default_value(std::vector<char>{}))") ==
            "CREATE TABLE \"t\" (\"a\" INTEGER NOT NULL, \"b\" TEXT DEFAULT (x'') NOT NULL)");
}

TEST_CASE("codegen: CREATE TABLE - DEFAULT string") {
    auto result = generate("CREATE TABLE t (x TEXT DEFAULT 'hello')");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(\"hello\"))));");
}

TEST_CASE("codegen: CREATE TABLE - DEFAULT expression with function") {
    auto result = generate("CREATE TABLE t (x TEXT DEFAULT (date('now')))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> x;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(date(\"now\")))));");
}

TEST_CASE("codegen: CREATE TABLE - DEFAULT with NOT NULL") {
    auto result = generate("CREATE TABLE t (x INTEGER NOT NULL DEFAULT 0)");
    REQUIRE(result == "struct T {\n"
                      "    int64_t x = 0;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"x\", &T::x, default_value(0))));");
}

TEST_CASE("codegen: CREATE TABLE - UNIQUE") {
    auto result = generate("CREATE TABLE t (email TEXT UNIQUE)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> email;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"email\", &T::email, unique())));");
}

TEST_CASE("codegen: CREATE TABLE - all constraints combined") {
    auto result = generate("CREATE TABLE users ("
                           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                           "name TEXT NOT NULL DEFAULT 'unnamed', "
                           "email TEXT UNIQUE)");
    REQUIRE(result == "struct Users {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::string name;\n"
                      "    std::optional<std::string> email;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"users\",\n"
                      "        make_column(\"id\", &Users::id, primary_key().autoincrement()),\n"
                      "        make_column(\"name\", &Users::name, default_value(\"unnamed\")),\n"
                      "        make_column(\"email\", &Users::email, unique())));");
}

TEST_CASE("codegen: CREATE TABLE - UNIQUE has no warnings") {
    auto result = generateFull("CREATE TABLE t (email TEXT UNIQUE)");
    REQUIRE(result.warnings.empty());
}

TEST_CASE("codegen: CREATE TABLE - UNIQUE ON CONFLICT generates warning") {
    auto result = generateFull("CREATE TABLE t (email TEXT UNIQUE ON CONFLICT IGNORE)");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                "UNIQUE ON CONFLICT clause on column 'email' is not supported by sqlite_orm::unique()"});
}

TEST_CASE("codegen: CREATE TABLE - CHECK constraint") {
    auto result = generate("CREATE TABLE t (age INTEGER CHECK(age > 0))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> age;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"age\", &T::age, check(c(&T::age) > 0))));");
}

// SQLite enforces every CHECK a column spells, so each becomes its own check(), in source order.
TEST_CASE("codegen: CREATE TABLE - several CHECKs on one column") {
    auto result = generateFull("CREATE TABLE t (a INTEGER CHECK(a > 0) CHECK(a < 10))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, check(c(&T::a) > 0), check(c(&T::a) < 10))));");
    REQUIRE(result.warnings.empty());
    REQUIRE(result.errors.empty());
}

// A CHECK that cannot be generated drops only itself; the other CHECKs of the column stay.
TEST_CASE("codegen: CREATE TABLE - a refused CHECK keeps the other CHECKs of its column") {
    auto result = generateFull("CREATE TABLE t (a BLOB CHECK (a <> x'0102') CHECK (a IS NOT NULL))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::vector<char>> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, check(is_not_null(&T::a)))));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"CHECK on column 'a' uses " + kDdlBlobLiteralReason("x'0102'") +
                                         ", so the generated column has no check()"}});
    REQUIRE(result.errors.empty());
}

TEST_CASE("codegen: CREATE TABLE - CHECK with function") {
    auto result = generate("CREATE TABLE t (name TEXT CHECK(length(name) > 0))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"name\", &T::name, check(length(&T::name) > 0))));");
}

TEST_CASE("codegen: CREATE TABLE - COLLATE NOCASE") {
    auto result = generate("CREATE TABLE t (name TEXT COLLATE NOCASE)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"name\", &T::name, collate_nocase())));");
}

TEST_CASE("codegen: CREATE TABLE - COLLATE RTRIM") {
    auto result = generate("CREATE TABLE t (name TEXT COLLATE RTRIM)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<std::string> name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"name\", &T::name, collate_rtrim())));");
}

TEST_CASE("codegen: CREATE TABLE - custom COLLATE generates warning") {
    auto result = generateFull("CREATE TABLE t (name TEXT COLLATE UNICODE)");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"COLLATE UNICODE on column 'name' is not a built-in collation in sqlite_orm"});
}

TEST_CASE("codegen: CREATE TABLE - all column constraints") {
    auto result = generate("CREATE TABLE users ("
                           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                           "name TEXT NOT NULL DEFAULT 'unnamed' CHECK(length(name) > 0) COLLATE NOCASE, "
                           "email TEXT UNIQUE)");
    REQUIRE(result == "struct Users {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::string name;\n"
                      "    std::optional<std::string> email;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"users\",\n"
                      "        make_column(\"id\", &Users::id, primary_key().autoincrement()),\n"
                      "        make_column(\"name\", &Users::name, default_value(\"unnamed\"), "
                      "check(length(&Users::name) > 0), collate_nocase()),\n"
                      "        make_column(\"email\", &Users::email, unique())));");
}

TEST_CASE("codegen: CREATE TABLE - REFERENCES simple") {
    auto result = generate("CREATE TABLE posts (user_id INTEGER REFERENCES users(id))");
    REQUIRE(result == "struct Posts {\n"
                      "    std::optional<int64_t> user_id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"posts\",\n"
                      "        make_column(\"user_id\", &Posts::user_id),\n"
                      "        foreign_key(&Posts::user_id).references(&Users::id)));");
}

// SQLite keeps every REFERENCES a column spells as a foreign key of its own, so each becomes its own
// foreign_key(), in source order.
TEST_CASE("codegen: CREATE TABLE - several REFERENCES on one column") {
    auto result = generate("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) REFERENCES admins(id) ON DELETE "
                           "CASCADE)");
    REQUIRE(result == "struct Posts {\n"
                      "    std::optional<int64_t> user_id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"posts\",\n"
                      "        make_column(\"user_id\", &Posts::user_id),\n"
                      "        foreign_key(&Posts::user_id).references(&Users::id),\n"
                      "        foreign_key(&Posts::user_id).references(&Admins::id).on_delete.cascade()));");
}

TEST_CASE("codegen: CREATE TABLE - REFERENCES ON DELETE CASCADE") {
    auto result = generate("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON DELETE CASCADE)");
    REQUIRE(result == "struct Posts {\n"
                      "    std::optional<int64_t> user_id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"posts\",\n"
                      "        make_column(\"user_id\", &Posts::user_id),\n"
                      "        foreign_key(&Posts::user_id).references(&Users::id).on_delete.cascade()));");
}

TEST_CASE("codegen: CREATE TABLE - REFERENCES both actions") {
    auto result =
        generate("CREATE TABLE posts (user_id INTEGER REFERENCES users(id) ON DELETE CASCADE ON UPDATE SET NULL)");
    REQUIRE(result ==
            "struct Posts {\n"
            "    std::optional<int64_t> user_id;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"posts\",\n"
            "        make_column(\"user_id\", &Posts::user_id),\n"
            "        foreign_key(&Posts::user_id).references(&Users::id).on_delete.cascade().on_update.set_null()));");
}

TEST_CASE("codegen: CREATE TABLE - REFERENCES with PK and other columns") {
    auto result = generate("CREATE TABLE posts ("
                           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                           "user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE, "
                           "title TEXT NOT NULL)");
    REQUIRE(result == "struct Posts {\n"
                      "    std::optional<int64_t> id;\n"
                      "    int64_t user_id = 0;\n"
                      "    std::string title;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"posts\",\n"
                      "        make_column(\"id\", &Posts::id, primary_key().autoincrement()),\n"
                      "        make_column(\"user_id\", &Posts::user_id),\n"
                      "        make_column(\"title\", &Posts::title),\n"
                      "        foreign_key(&Posts::user_id).references(&Users::id).on_delete.cascade()));");
}

TEST_CASE("codegen: CREATE TABLE - table-level FOREIGN KEY") {
    auto result = generate("CREATE TABLE posts ("
                           "id INTEGER PRIMARY KEY, "
                           "user_id INTEGER, "
                           "FOREIGN KEY(user_id) REFERENCES users(id) ON DELETE CASCADE)");
    REQUIRE(result == "struct Posts {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<int64_t> user_id;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"posts\",\n"
                      "        make_column(\"id\", &Posts::id, primary_key()),\n"
                      "        make_column(\"user_id\", &Posts::user_id),\n"
                      "        foreign_key(&Posts::user_id).references(&Users::id).on_delete.cascade()));");
}

TEST_CASE("codegen: CREATE TABLE - GENERATED ALWAYS AS STORED") {
    auto result =
        generate("CREATE TABLE t (id INTEGER PRIMARY KEY, full_name TEXT GENERATED ALWAYS AS (id + 1) STORED)");
    REQUIRE(result ==
            "struct T {\n"
            "    std::optional<int64_t> id;\n"
            "    std::optional<std::string> full_name;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"t\",\n"
            "        make_column(\"id\", &T::id, primary_key()),\n"
            "        make_column(\"full_name\", &T::full_name, generated_always_as(c(&T::id) + 1).stored())));");
}

TEST_CASE("codegen: CREATE TABLE - AS VIRTUAL shorthand") {
    auto result = generate("CREATE TABLE t (id INTEGER, v INTEGER AS (id * 2) VIRTUAL)");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<int64_t> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id),\n"
                      "        make_column(\"v\", &T::v, as(c(&T::id) * 2).virtual_())));");
}

TEST_CASE("codegen: CREATE TABLE - GENERATED ALWAYS AS no storage type") {
    auto result = generate("CREATE TABLE t (id INTEGER, v INTEGER GENERATED ALWAYS AS (id + 10))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<int64_t> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id),\n"
                      "        make_column(\"v\", &T::v, generated_always_as(c(&T::id) + 10))));");
}

TEST_CASE("codegen: CREATE TABLE - table-level PRIMARY KEY") {
    auto result = generate("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a, b))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<std::string> b;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        primary_key(&T::a, &T::b)));");
}

// Why the direction of a column-level key is generated and the direction of a table-level one is
// not, read off the pinned sqlite_orm: one serializer writes `PRIMARY KEY DESC` where a column
// constraint goes, the other writes the same keyword before the column list of a table
// constraint, which SQLite has no grammar for. Should upstream start spelling the direction per
// key column, this case goes red and asks for the table-level direction to be generated too.
TEST_CASE("codegen: sqlite_orm writes the direction of a column-level PRIMARY KEY back") {
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a, primary_key().desc()), make_column("b", &T::b))") ==
            R"(CREATE TABLE "t" ("a" INTEGER PRIMARY KEY DESC NOT NULL, "b" TEXT NOT NULL))");
}

TEST_CASE("codegen: sqlite_orm cannot write the direction of a table-level PRIMARY KEY") {
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a), make_column("b", &T::b), primary_key(&T::a, &T::b))") ==
            R"(CREATE TABLE "t" ("a" INTEGER NOT NULL, "b" TEXT NOT NULL, PRIMARY KEY("a", "b")))");
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a), make_column("b", &T::b), primary_key(&T::a, &T::b).desc())") ==
            "threw SQL logic error");
}

// The reality the warnings about an infinity in a constraint rest on, measured rather than assumed:
// the mapping compiles and it is `sync_schema()` that throws, on the pinned sqlite_orm and the
// libsqlite3 the tests link. The same clause holding a value the serializer can write goes through,
// so what SQLite refuses is the `inf` and not the shape of the clause; the column a default sits on
// is an INTEGER one here because the probe's struct has no double member, and the DDL sqlite_orm
// writes the value into is the same either way. Should upstream start writing an infinity as a
// spelling SQLite reads as a number — `9e999` is one — these cases go red and ask for the warnings
// to go with them.
TEST_CASE("codegen: CREATE TABLE - an infinity in a constraint is what sync_schema() throws on") {
    REQUIRE(
        syncedTableSql(
            R"(make_column("a", &T::a, default_value(std::numeric_limits<double>::infinity())), make_column("b", &T::b))") ==
        "threw SQL logic error");
    REQUIRE(
        syncedTableSql(
            R"(make_column("a", &T::a), make_column("b", &T::b), check(c(&T::a) < std::numeric_limits<double>::infinity()))") ==
        "threw SQL logic error");
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a, default_value(1.5)), make_column("b", &T::b))") ==
            R"(CREATE TABLE "t" ("a" INTEGER DEFAULT (1.5) NOT NULL, "b" TEXT NOT NULL))");
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a), make_column("b", &T::b), check(c(&T::a) < 1.5))") ==
            R"(CREATE TABLE "t" ("a" INTEGER NOT NULL, "b" TEXT NOT NULL, CHECK ("a" < 1.5)))");
}

// A table-level key takes plain member pointers, and there is no place in `primary_key(&T::a,
// &T::b)` for a direction of one of them: `primary_key(...).desc()` writes the keyword before the
// list (`PRIMARY KEY DESC("a","b")`), which SQLite refuses as `near "DESC": syntax error`, and
// `indexed_column(&T::a).desc()` is not a key column sqlite_orm compiles at all. So the DESC is
// dropped, and said to be dropped.
TEST_CASE("codegen: CREATE TABLE - a DESC in a table-level PRIMARY KEY is not generated") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a DESC, b))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"DESC on column 'a' of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen"});
}

// The conflict clause of a table-level key has no spelling sqlite_orm writes back: `unique(...)` has
// no `on_conflict_*()`, and the one `primary_key(...)` has puts the clause before the column list,
// which SQLite refuses. Should upstream start writing it after the list, this case goes red and asks
// for the clause to be generated.
TEST_CASE("codegen: sqlite_orm cannot write the conflict clause of a table-level PRIMARY KEY") {
    REQUIRE(
        syncedTableSql(
            R"(make_column("a", &T::a), make_column("b", &T::b), primary_key(&T::a, &T::b).on_conflict_replace())") ==
        "threw SQL logic error");
}

TEST_CASE("codegen: CREATE TABLE - ON CONFLICT of a table-level PRIMARY KEY is not generated") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a, b) ON CONFLICT REPLACE)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"ON CONFLICT REPLACE of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen"});
}

TEST_CASE("codegen: CREATE TABLE - ON CONFLICT of a table-level UNIQUE is not generated") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, UNIQUE (a, b) ON CONFLICT IGNORE)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        sqlite_orm::unique(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"ON CONFLICT IGNORE of a table-level UNIQUE is not supported in "
                                        "sqlite_orm — ignored in codegen"});
}

// sqlite_orm has no table-level AUTOINCREMENT: `primary_key(&T::a).autoincrement()` is written
// `PRIMARY KEY("a") AUTOINCREMENT`, after the parentheses, where SQLite answers with a syntax error.
// The column-level spelling is the same rowid alias. Should upstream start writing the keyword inside
// the list, this case goes red and asks for the table-level key to be generated as written.
TEST_CASE("codegen: sqlite_orm cannot write the AUTOINCREMENT of a table-level PRIMARY KEY") {
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a), make_column("b", &T::b), primary_key(&T::a).autoincrement())") ==
            "threw SQL logic error");
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a, primary_key().autoincrement()), make_column("b", &T::b))") ==
            R"(CREATE TABLE "t" ("a" INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, "b" TEXT NOT NULL))");
}

// So `PRIMARY KEY(id AUTOINCREMENT)` — one INTEGER column of a rowid table, the only key the
// validator lets carry it — is written on its column, which PRAGMA table_info reads alike.
TEST_CASE("codegen: CREATE TABLE - AUTOINCREMENT of a table-level PRIMARY KEY is generated on the column") {
    const auto result = generateFull("CREATE TABLE t (id INTEGER, name TEXT, PRIMARY KEY (id AUTOINCREMENT))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> id;\n"
                           "    std::optional<std::string> name;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"id\", &T::id, primary_key().autoincrement()),\n"
                           "        make_column(\"name\", &T::name)));");
    REQUIRE(result.warnings.empty());
}

// The column spelling has a place for the conflict clause, so it is kept rather than told about; the
// collation and the direction it has none for are dropped as from any table-level key.
TEST_CASE("codegen: CREATE TABLE - a table-level AUTOINCREMENT key keeps ON CONFLICT and drops DESC") {
    const auto result = generateFull("CREATE TABLE t (id INTEGER, name TEXT, PRIMARY KEY (id COLLATE NOCASE DESC "
                                     "AUTOINCREMENT) ON CONFLICT REPLACE)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> id;\n"
                           "    std::optional<std::string> name;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"id\", &T::id, primary_key().on_conflict_replace().autoincrement()),\n"
                           "        make_column(\"name\", &T::name)));");
    REQUIRE(
        result.warnings ==
        std::vector<CodegenWarning>{
            "COLLATE NOCASE on column 'id' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored "
            "in codegen",
            "DESC on column 'id' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored in codegen"});
}

// The clause is told about after the spelling of the key columns, in the order SQLite spells them.
TEST_CASE("codegen: CREATE TABLE - DESC and ON CONFLICT of a table-level PRIMARY KEY are both told about") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a DESC, b) ON CONFLICT ABORT)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                "DESC on column 'a' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored in codegen",
                "ON CONFLICT ABORT of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored in codegen"});
}

// An ASC is the direction SQLite takes anyway, so dropping it costs nothing and is worth no warning.
TEST_CASE("codegen: CREATE TABLE - an ASC in a table-level PRIMARY KEY is silent") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (a ASC, b))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
}

// A name a table-level PRIMARY KEY spells twice is one key column, not two: SQLite gives the
// column a single position in the key, and `PRAGMA table_info` answers `pk = 1` for the `a` of
// `PRIMARY KEY(a, a)` and nothing for a second place. sqlite_orm ranks a key column by the last
// place its name takes in `primary_key(...)`, so a repeat used to make it rank `a` second, disagree
// with the stored table and drop it on `sync_schema()` — see the live database case in
// tests/schema_pipeline_tests.cpp. The name is written once, and over an INTEGER column that costs
// something the reader is told about: a key of one term is the shape SQLite aliases the rowid onto,
// and the two-term key written here is not. The live database case pins that price as well.
TEST_CASE("codegen: CREATE TABLE - a column a table-level PRIMARY KEY repeats is named once") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, c TEXT, PRIMARY KEY (a, a))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "    std::optional<std::string> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{kRepeatedKeyColumnBecomesAliasWarning("a")});
}

// The price is the alias, not the collapse: a key left over a TEXT column is no rowid alias however
// few terms it has, so the collapse changes nothing and is not reported. Checked against sqlite3
// 3.51.0, where an INSERT naming neither key column stores NULL in it under both spellings of the
// key. What is reported is the one-column key the generated code writes, whose member insert()
// leaves out.
TEST_CASE("codegen: CREATE TABLE - a repeated TEXT key column is collapsed with only insert() to report") {
    const auto result = generateFull("CREATE TABLE t (a TEXT, b INTEGER, PRIMARY KEY (a, a))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kTableKeyMemberWarning("a", "std::string", false), SourceLocation{1, 17}, 1},
                               });
}

// A WITHOUT ROWID table has no rowid to alias onto a column, so collapsing its key costs nothing
// either — and SQLite collapses the repeat out of such a key itself, in convertToWithoutRowidTable.
TEST_CASE("codegen: CREATE TABLE - a repeated key column of a WITHOUT ROWID table reports nothing") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a, a)) WITHOUT ROWID");
    REQUIRE(result.code == "struct T {\n"
                           "    int64_t a = 0;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a)).without_rowid());");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
}

// The place the name first takes is the place it keeps: SQLite reads `PRIMARY KEY(b, a, b)` as a
// key over `b` then `a` (`pk = 1` for `b`, `pk = 2` for `a`), not over `a` then `b`.
TEST_CASE("codegen: CREATE TABLE - a repeated key column keeps the place it is first spelled at") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (b, a, b))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::b, &T::a)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
}

// The repeat is the same column however it is spelled, because that is how SQLite resolves a
// constraint's column name: `A`, `"a"` and `[a]` all name the column declared `a`. The repeats sit
// before `b` is named, though, so the key they make is one no `primary_key(...)` is read back as —
// sqlite3 3.51.0 reports `pk = 1` for `a` and `pk = 3` for `b`, and the generated key ranks `b`
// second. That is reported rather than collapsed away quietly.
TEST_CASE("codegen: CREATE TABLE - a key column repeated under another spelling is named once") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (A, \"a\", [a], b))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{kRepeatedKeyColumnLeavesAGapWarning("a")});
}

// A repeat standing before a column the key has not named yet takes a rank from it: SQLite ranks a
// key column of a rowid table by the term its name is first spelled at, so `PRIMARY KEY(a, a, b)`
// is `pk = 1` for `a` and `pk = 3` for `b`, with nothing at 2. Naming each column once ranks `b`
// second, naming the repeat as written ranks `a` second (sqlite_orm takes the last place a name
// holds), and neither is the stored key — so `sync_schema()` drops the table. The generated code
// stays the collapsed one, the shorter of the two, and the report says what it costs. The live
// database case is in tests/schema_pipeline_tests.cpp.
TEST_CASE("codegen: CREATE TABLE - a key column repeated before the key names the rest is reported") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, c TEXT, PRIMARY KEY (a, a, b))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "    std::optional<std::string> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{kRepeatedKeyColumnLeavesAGapWarning("a")});
}

// The gap is about where the repeat stands, not about which column is repeated: `PRIMARY KEY(a, b,
// b, c)` leaves `c` at `pk = 4` while the collapsed key ranks it third, and it is the repeated `b`
// the report names.
TEST_CASE("codegen: CREATE TABLE - a repeat in the middle of a key is reported for the column it repeats") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, c TEXT, PRIMARY KEY (a, b, b, c))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "    std::optional<std::string> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c),\n"
                           "        primary_key(&T::a, &T::b, &T::c)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{kRepeatedKeyColumnLeavesAGapWarning("b")});
}

// However many times the repeat is spelled, the report is one — it is the key that cannot be
// written, not each occurrence of the name. sqlite3 3.51.0 ranks the `b` of
// `PRIMARY KEY(a, a, a, b)` fourth.
TEST_CASE("codegen: CREATE TABLE - a key column repeated twice over is reported once") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, c TEXT, PRIMARY KEY (a, a, a, b))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "    std::optional<std::string> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{kRepeatedKeyColumnLeavesAGapWarning("a")});
}

// A WITHOUT ROWID table leaves no gap to miss: SQLite drops the repeat out of the key itself there
// (convertToWithoutRowidTable) and ranks what is left one after another, which is exactly what
// naming each column once writes — `pk = 1` for `a` and `pk = 2` for `b`. Nothing to report.
TEST_CASE("codegen: CREATE TABLE - a repeat before the rest of a WITHOUT ROWID key reports nothing") {
    const auto result =
        generateFull("CREATE TABLE t (a INTEGER, b INTEGER, c TEXT, PRIMARY KEY (a, a, b)) WITHOUT ROWID");
    REQUIRE(result.code == "struct T {\n"
                           "    int64_t a = 0;\n"
                           "    int64_t b = 0;\n"
                           "    std::optional<std::string> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c),\n"
                           "        primary_key(&T::a, &T::b)).without_rowid());");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{});
}

// Dropping the repeat drops what it was spelled with, and a DESC is still worth telling about: the
// occurrence left out of the generated key carried one.
TEST_CASE("codegen: CREATE TABLE - a DESC on a repeated key column is still reported") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a, a DESC))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{kRepeatedKeyColumnBecomesAliasWarning("a"),
                                        "DESC on column 'a' of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen"});
}

// A key may spell the same thing twice as well as the same column, and both occurrences of
// `PRIMARY KEY(a COLLATE NOCASE DESC, a COLLATE NOCASE DESC)` have the very same thing to say.
// Saying it twice points the reader at two places where there is one to fix, so a message already
// collected for this key is left at the one it was collected at.
TEST_CASE("codegen: CREATE TABLE - a spelling repeated on a repeated key column is reported once") {
    const auto result =
        generateFull("CREATE TABLE t (a TEXT, b INTEGER, PRIMARY KEY (a COLLATE NOCASE DESC, a COLLATE NOCASE DESC))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"COLLATE NOCASE on column 'a' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored "
                 "in codegen"},
                {"DESC on column 'a' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored in "
                 "codegen"},
                {kTableKeyMemberWarning("a", "std::string", false), SourceLocation{1, 17}, 1},
            });
}

// SQLite makes the column of a single-column key the rowid alias only when its declared type is
// INTEGER exactly, so an `INT` key column is an ordinary one, and an INSERT leaving it out stores
// NULL there. The member is int64_t, which sqlite_orm declares INTEGER, so in a database created
// from the generated code the same key is the alias and the INSERT stores the next rowid — see the
// live database case in tests/schema_pipeline_tests.cpp. Nothing sqlite_orm offers writes the
// type as declared, so the divergence is reported, anchored on the type it comes from.
TEST_CASE("codegen: CREATE TABLE - a table-level key over an INT column is reported as a rowid alias once generated") {
    const auto result = generateFull("CREATE TABLE t (a INT, b INTEGER, PRIMARY KEY (a))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kMappedTypeBecomesAliasWarning("a", "INT", "int64_t"), SourceLocation{1, 19}, 3},
                               });
}

// The column-level key is the same key, and a BOOLEAN column maps to a bool, which sqlite_orm
// declares INTEGER as well.
TEST_CASE("codegen: CREATE TABLE - a column-level key over a BOOLEAN column is reported as a rowid alias") {
    const auto result = generateFull("CREATE TABLE t (a BOOLEAN PRIMARY KEY, b INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<bool> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, primary_key()),\n"
                           "        make_column(\"b\", &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kMappedTypeBecomesAliasWarning("a", "BOOLEAN", "bool"), SourceLocation{1, 19}, 7},
                               });
}

// SQLite compares the whole declared type, so `INTEGER(10)` is no alias (sqlite3 3.51.0 stores NULL
// for an INSERT leaving the column out), while the member it maps to is declared plain INTEGER.
TEST_CASE("codegen: CREATE TABLE - a key over an INTEGER(10) column is reported as a rowid alias") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER(10) PRIMARY KEY, b INTEGER)");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {kMappedTypeBecomesAliasWarning("a", "INTEGER(10)", "int64_t"), SourceLocation{1, 19}, 11},
            });
}

// STRICT makes the key column NOT NULL, so SQLite refuses the INSERT that leaves it out; the alias
// in a created database takes it instead. The member is no optional, and the report is the same.
TEST_CASE("codegen: CREATE TABLE - a key over an INT column of a STRICT table is reported as a rowid alias") {
    const auto result = generateFull("CREATE TABLE t (a INT, b INTEGER, PRIMARY KEY (a)) STRICT");
    REQUIRE(result.code == "struct T {\n"
                           "    int64_t a = 0;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"STRICT is not yet supported in sqlite_orm and was ignored for table t (converted as a regular "
                 "table)"},
                {kMappedTypeBecomesAliasWarning("a", "INT", "int64_t"), SourceLocation{1, 19}, 3},
            });
}

// A key repeating an INT column is collapsed to one column as an INTEGER one is, but the reason the
// generated key is an alias is the type, not the repeat — an INT key of one term is no alias in
// SQLite either — so the type is what is reported, and the report about the repeat, which is about
// a column declared INTEGER, is not. The report speaks of the generated key, which is over `a`
// alone, rather than of the two-term key written here.
TEST_CASE("codegen: CREATE TABLE - a key repeating an INT column reports the type rather than the repeat") {
    const auto result = generateFull("CREATE TABLE t (a INT, b INTEGER, PRIMARY KEY (a, a))");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kMappedTypeBecomesAliasWarning("a", "INT", "int64_t"), SourceLocation{1, 19}, 3},
                               });
}

// A column-level DESC, which sqlite_orm writes back, keeps the column an ordinary one in both
// databases, INTEGER or not — but sqlite_orm decides what insert() writes by the member's type
// alone, so the member of the key is still left out of every row it inserts: the database the
// header was generated from gets NULL there, and so does one created from the generated code.
// Measured on a live database in tests/schema_pipeline_tests.cpp.
TEST_CASE("codegen: CREATE TABLE - a DESC key over an integral column reports the member insert() leaves out") {
    const auto result = generateFull("CREATE TABLE t (a INT PRIMARY KEY DESC, b INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, primary_key().desc()),\n"
                           "        make_column(\"b\", &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kDescKeyMemberLeftOutWarning("a", "INT", "int64_t"), SourceLocation{1, 19}, 3},
                               });
    REQUIRE(generateFull("CREATE TABLE t (a INTEGER PRIMARY KEY DESC, b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kDescKeyMemberLeftOutWarning("a", "INTEGER", "int64_t"), SourceLocation{1, 19}, 7},
            });
}

// sqlite_orm leaves the column of a key over one column out of insert() when it has a DEFAULT, as
// it does for an integral member, so a TEXT key with a DEFAULT gets the DEFAULT rather than the
// member's value and the second row inserted repeats it. Measured on a live database in
// tests/schema_pipeline_tests.cpp; the report is anchored on the DEFAULT it comes from.
TEST_CASE("codegen: CREATE TABLE - a column-level key over a TEXT column with a DEFAULT reports the member insert() "
          "leaves out") {
    const auto result = generateFull("CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT 'x', b INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, primary_key(), default_value(\"x\")),\n"
                           "        make_column(\"b\", &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kDefaultKeyMemberLeftOutWarning("a", "std::string"), SourceLocation{1, 44}, 3},
                               });
}

// A key written on the table is left out the same way, and so is one of a WITHOUT ROWID table,
// where sqlite_orm leaves out every column of a table-level key that has a DEFAULT. A REAL key is
// no different from a TEXT one.
TEST_CASE("codegen: CREATE TABLE - a table-level key over a column with a DEFAULT reports the member insert() "
          "leaves out") {
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT 'x', b INTEGER, PRIMARY KEY (a))").warnings ==
            std::vector<CodegenWarning>{
                {kDefaultKeyMemberLeftOutWarning("a", "std::string"), SourceLocation{1, 32}, 3},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT 'x', b INTEGER, PRIMARY KEY (a)) WITHOUT ROWID").warnings ==
            std::vector<CodegenWarning>{
                {kDefaultKeyMemberLeftOutWarning("a", "std::string"), SourceLocation{1, 32}, 3},
            });
    REQUIRE(generateFull("CREATE TABLE t (a REAL PRIMARY KEY DEFAULT 1.5, b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kDefaultKeyMemberLeftOutWarning("a", "double"), SourceLocation{1, 44}, 3},
            });
}

// A DEFAULT NULL is left out the same way, but SQLite answers the NULL it fills in by whether it
// enforces NOT NULL on the key: a rowid table takes NULL in a key that is no alias, every row of
// it, while a WITHOUT ROWID table, a declared NOT NULL and STRICT refuse the first row already. The
// generated code drops STRICT but keeps the member of such a key no optional, which sqlite_orm
// declares NOT NULL, so a database created from it refuses the row as well. Checked against sqlite3
// 3.51.0 and the pinned sqlite_orm on a live database (tests/schema_pipeline_tests.cpp).
TEST_CASE("codegen: CREATE TABLE - a key over one column with a DEFAULT NULL reports what SQLite makes of the NULL "
          "insert() leaves to it") {
    const std::string stored =
        "in the database the header was generated from and in one created from the generated code alike, that "
        "INSERT stores NULL rather than the member's value, and SQLite takes every such row, as a key that is no "
        "rowid alias holds NULL as often as it is given. ";
    const std::string refused =
        "in the database the header was generated from and in one created from the generated code alike, that "
        "INSERT is refused from the first row on (\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on the "
        "key where it is declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm declares it NOT NULL for the "
        "member, which is no optional, in the table it creates. ";

    const auto rowid = generateFull("CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT NULL, b INTEGER)");
    REQUIRE(rowid.code == "struct T {\n"
                          "    std::optional<std::string> a;\n"
                          "    std::optional<int64_t> b;\n"
                          "};\n"
                          "\n"
                          "auto storage = make_storage(\"\",\n"
                          "    make_table(\"t\",\n"
                          "        make_column(\"a\", &T::a, primary_key(), default_value(nullptr)),\n"
                          "        make_column(\"b\", &T::b)));");
    REQUIRE(rowid.warnings ==
            std::vector<CodegenWarning>{
                {kNullDefaultKeyMemberLeftOutWarning("a", "std::string", stored), SourceLocation{1, 44}, 4},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT NULL, b INTEGER, PRIMARY KEY(a)) WITHOUT ROWID").warnings ==
            std::vector<CodegenWarning>{
                {kNullDefaultKeyMemberLeftOutWarning("a", "std::string", refused), SourceLocation{1, 32}, 4},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT NOT NULL PRIMARY KEY DEFAULT NULL, b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kNullDefaultKeyMemberLeftOutWarning("a", "std::string", refused), SourceLocation{1, 53}, 4},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT NULL, b INTEGER) STRICT").warnings ==
            std::vector<CodegenWarning>{
                {"STRICT is not yet supported in sqlite_orm and was ignored for table t (converted as a regular "
                 "table)"},
                {kNullDefaultKeyMemberLeftOutWarning("a", "std::string", refused), SourceLocation{1, 44}, 4},
            });
}

// A DEFAULT that is no NULL literal but gives NULL is reported as a DEFAULT NULL is: a CAST, a
// COLLATE or a unary operator keeps the NULL of its operand, and an operator other than AND, OR and
// the IS family gives NULL when an operand does. Checked against sqlite3 3.51.0 and the pinned
// sqlite_orm on a live database (tests/schema_pipeline_tests.cpp).
TEST_CASE("codegen: CREATE TABLE - a key over one column with a DEFAULT expression that gives NULL reports what "
          "SQLite makes of the NULL") {
    const std::string stored =
        "in the database the header was generated from and in one created from the generated code alike, that "
        "INSERT stores NULL rather than the member's value, and SQLite takes every such row, as a key that is no "
        "rowid alias holds NULL as often as it is given. ";
    const std::string refused =
        "in the database the header was generated from and in one created from the generated code alike, that "
        "INSERT is refused from the first row on (\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on the "
        "key where it is declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm declares it NOT NULL for the "
        "member, which is no optional, in the table it creates. ";

    const auto rowid = generateFull("CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (CAST(NULL AS TEXT)), b INTEGER)");
    REQUIRE(rowid.code ==
            "struct T {\n"
            "    std::optional<std::string> a;\n"
            "    std::optional<int64_t> b;\n"
            "};\n"
            "\n"
            "auto storage = make_storage(\"\",\n"
            "    make_table(\"t\",\n"
            "        make_column(\"a\", &T::a, primary_key(), default_value(cast<std::string>(nullptr))),\n"
            "        make_column(\"b\", &T::b)));");
    REQUIRE(rowid.warnings ==
            std::vector<CodegenWarning>{
                {kNullDefaultKeyMemberLeftOutWarning("a", "std::string", stored), SourceLocation{1, 45}, 18},
            });
    for (const std::string_view sql: {
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (NULL || 'x'), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (-NULL), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (NULL = 1), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (1 + CAST(NULL AS INTEGER)), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (NULL AND NULL), b INTEGER)",
         }) {
        CAPTURE(sql);
        const auto warnings = generateFull(sql).warnings;
        REQUIRE(warnings.size() == 1);
        REQUIRE(warnings[0].message == kNullDefaultKeyMemberLeftOutWarning("a", "std::string", stored));
    }
    REQUIRE(
        generateFull("CREATE TABLE t (a TEXT NOT NULL PRIMARY KEY DEFAULT (CAST(NULL AS TEXT)), b INTEGER)").warnings ==
        std::vector<CodegenWarning>{
            {kNullDefaultKeyMemberLeftOutWarning("a", "std::string", refused), SourceLocation{1, 54}, 18},
        });
}

// A DEFAULT expression that never gives NULL is reported as a literal one is: its second row
// repeats the key. A comparison, a concatenation and a CAST of values that are no NULL give no NULL,
// and IS never does; nor does arithmetic over finite numbers far from an infinity: `1.5 + 1` is 2.5.
TEST_CASE("codegen: CREATE TABLE - a key over one column with a DEFAULT expression that gives no NULL reports the "
          "repeat") {
    for (const std::string_view sql: {
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (CAST('x' AS TEXT)), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT ('a' || 'b'), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (NULL IS NULL), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (1 < 2 AND 'x' <> 'y'), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT CURRENT_TIMESTAMP, b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (1.5 + 1), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (-2 * TRUE - 9223372036854775807), b INTEGER)",
         }) {
        CAPTURE(sql);
        const auto warnings = generateFull(sql).warnings;
        REQUIRE(warnings.size() == 1);
        REQUIRE(warnings[0].message == kDefaultKeyMemberLeftOutWarning("a", "std::string"));
    }
}

// A DEFAULT whose NULL is not told before it runs — a function, a division, which gives NULL for a zero divisor,
// arithmetic that may reach an infinity, which gives NULL for a NaN, AND or OR over a NULL — names what the key does
// with a repeated value and with NULL alike: `nullif(1, 1)`, `1e999 * 0`, `'1e999' * 0` and `1e308 * 10 - 1e308 * 10`
// give NULL and `lower('X')` gives 'x'. Checked against sqlite3 3.51.0 and the pinned sqlite_orm on a live database
// (tests/schema_pipeline_tests.cpp).
TEST_CASE("codegen: CREATE TABLE - a key over one column with a DEFAULT that may give NULL reports both outcomes") {
    const std::string stored =
        "SQLite takes every such row, as a key that is no rowid alias holds NULL as often as it is given. ";
    const std::string refused =
        "the INSERT is refused (\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on the key where it is "
        "declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm declares it NOT NULL for the member, which is "
        "no optional, in the table it creates. ";

    REQUIRE(generateFull("CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (nullif(1, 1)), b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kDefaultOrNullKeyMemberLeftOutWarning("a", "std::string", stored), SourceLocation{1, 45}, 12},
            });
    for (const std::string_view sql: {
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (lower('X')), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (1 / 0), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT ('1e999' * 0), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (1e308 * 10 - 1e308 * 10), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (-('1e999' * 0)), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (NULL AND 0), b INTEGER)",
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (CASE WHEN 1 THEN NULL END), b INTEGER)",
         }) {
        CAPTURE(sql);
        const auto warnings = generateFull(sql).warnings;
        REQUIRE(warnings.size() == 1);
        REQUIRE(warnings[0].message == kDefaultOrNullKeyMemberLeftOutWarning("a", "std::string", stored));
    }
    REQUIRE(generateFull("CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT (1e999 * 0), b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kDefaultOrNullKeyMemberLeftOutWarning("a", "std::string", stored), SourceLocation{1, 45}, 9},
                {"the DEFAULT of column 'a' uses 1e999, an infinity: sqlite_orm writes an infinity into DDL as "
                 "`inf`, which SQLite reads as a column name rather than as a number, so sync_schema() throws "
                 "instead of creating table t (sqlite_orm writes a DEFAULT in parentheses, and SQLite answers "
                 "DEFAULT (inf) with \"default value of column [a] is not constant\")",
                 SourceLocation{1, 45},
                 5},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT NOT NULL PRIMARY KEY DEFAULT (nullif(1, 1)), b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kDefaultOrNullKeyMemberLeftOutWarning("a", "std::string", refused), SourceLocation{1, 54}, 12},
            });
}

// The keys with a DEFAULT insert() writes, or that are reported for another reason: a column-level
// key of a WITHOUT ROWID table, whose member sqlite_orm binds; a DEFAULT on a column the key is not
// over; an integral member, reported as such and once; and the rowid alias,
// which SQLite fills in by design. Checked against sqlite3 3.51.0 and the pinned sqlite_orm.
TEST_CASE("codegen: CREATE TABLE - a key with a DEFAULT that insert() writes reports nothing about the DEFAULT") {
    for (const std::string_view sql: {
             "CREATE TABLE t (a TEXT PRIMARY KEY DEFAULT 'x', b INTEGER) WITHOUT ROWID",
             "CREATE TABLE t (a INTEGER PRIMARY KEY DEFAULT 5, b INTEGER)",
             "CREATE TABLE t (a TEXT DEFAULT 'x', b TEXT PRIMARY KEY)",
         }) {
        CAPTURE(sql);
        REQUIRE(generateFull(sql).warnings == std::vector<CodegenWarning>{});
    }
    REQUIRE(generateFull("CREATE TABLE t (a INT PRIMARY KEY DEFAULT 5, b INTEGER)").warnings ==
            std::vector<CodegenWarning>{
                {kMappedTypeBecomesAliasWarning("a", "INT", "int64_t"), SourceLocation{1, 19}, 3},
            });
}

// The keys insert() writes right in both databases, or refuses to compile for: a key of two columns,
// which sqlite_orm writes whole; a WITHOUT ROWID table, whose key insert() always writes; a column
// declared INTEGER, in any quoting, which is the alias on both sides; and a column-level key whose
// member is not integral, which insert() refuses to compile for. A table-level key over such a member
// does compile, and is reported below. Checked against sqlite3 3.51.0 and the pinned sqlite_orm.
TEST_CASE("codegen: CREATE TABLE - a key that is the rowid alias on both sides or on neither reports nothing") {
    for (const std::string_view sql: {
             "CREATE TABLE t (a INT, b INTEGER, PRIMARY KEY (a, b))",
             "CREATE TABLE t (a INT, b INTEGER, PRIMARY KEY (a)) WITHOUT ROWID",
             "CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY (a))",
             "CREATE TABLE t (a \"INTEGER\" PRIMARY KEY, b INTEGER)",
             "CREATE TABLE t (a [integer], b INTEGER, PRIMARY KEY (a))",
             "CREATE TABLE t (a TEXT PRIMARY KEY, b INTEGER)",
             "CREATE TABLE t (a TEXT, b INTEGER, PRIMARY KEY (a)) WITHOUT ROWID",
             "CREATE TABLE t (a REAL, b REAL, PRIMARY KEY (a, b))",
         }) {
        CAPTURE(sql);
        REQUIRE(generateFull(sql).warnings == std::vector<CodegenWarning>{});
    }
}

// sqlite_orm leaves the member of a single-column table-level key of a rowid table out of insert()
// whatever its type, and its static_assert asks only about a column-level primary_key(), so the
// call compiles. On a live database, `insert(T{"k", 7})` twice stores (NULL, 7) and (NULL, 8) in the
// source table and in one sync_schema() creates alike, for TEXT, REAL and no type; where the key is
// NOT NULL or the table STRICT both inserts throw "constraint failed". `replace()` and
// `insert(o, columns(...))` store 'k'. Checked against sqlite3 3.51.0 and the pinned sqlite_orm.
TEST_CASE("codegen: CREATE TABLE - a table-level key over a member that is not integral reports insert()") {
    REQUIRE(generateFull("CREATE TABLE t (a TEXT, b INTEGER, PRIMARY KEY (a))").warnings ==
            std::vector<CodegenWarning>{
                {kTableKeyMemberWarning("a", "std::string", false), SourceLocation{1, 17}, 1},
            });
    REQUIRE(generateFull("CREATE TABLE t (a REAL, b INTEGER, PRIMARY KEY (a))").warnings ==
            std::vector<CodegenWarning>{
                {kTableKeyMemberWarning("a", "double", false), SourceLocation{1, 17}, 1},
            });
    REQUIRE(generateFull("CREATE TABLE t (\"Key\", b INTEGER, PRIMARY KEY (\"Key\"))").warnings ==
            std::vector<CodegenWarning>{
                {kTableKeyMemberWarning("Key", "std::vector<char>", false), SourceLocation{1, 17}, 5},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT NOT NULL, b INTEGER, PRIMARY KEY (a))").warnings ==
            std::vector<CodegenWarning>{
                {kTableKeyMemberWarning("a", "std::string", true), SourceLocation{1, 17}, 1},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT, b INTEGER, PRIMARY KEY (a)) STRICT").warnings ==
            std::vector<CodegenWarning>{
                {"STRICT is not yet supported in sqlite_orm and was ignored for table t (converted as a regular "
                 "table)"},
                {kTableKeyMemberWarning("a", "std::string", true), SourceLocation{1, 17}, 1},
            });
}

// sqlite_orm leaves out every column of a table-level key that has a DEFAULT, not only the column of
// a key over one: `insert(T{"k", 7})` and `insert(T{"m", 8})` store ('x', 7) and ('x', 8), and a third
// row repeating 8 is refused by the key, in a rowid table and a WITHOUT ROWID one alike. Each such
// column of the key is reported, an integral one too, anchored on its DEFAULT; a DEFAULT on a column
// the key is not over is not. Measured on a live database in tests/schema_pipeline_tests.cpp.
TEST_CASE("codegen: CREATE TABLE - a column with a DEFAULT in a table-level key over more columns reports the "
          "member insert() leaves out") {
    const std::string stored =
        ": in the database the header was generated from and in one created from the generated code alike, that "
        "INSERT stores the column's DEFAULT rather than the member's value, and a row whose other key columns "
        "repeat those of a row stored that way is refused as a repeat of the key (\"UNIQUE constraint failed\"). ";
    const auto rowid = generateFull("CREATE TABLE t (a TEXT DEFAULT 'x', b INTEGER, c INTEGER, PRIMARY KEY(a, b))");
    REQUIRE(rowid.code == "struct T {\n"
                          "    std::optional<std::string> a;\n"
                          "    std::optional<int64_t> b;\n"
                          "    std::optional<int64_t> c;\n"
                          "};\n"
                          "\n"
                          "auto storage = make_storage(\"\",\n"
                          "    make_table(\"t\",\n"
                          "        make_column(\"a\", &T::a, default_value(\"x\")),\n"
                          "        make_column(\"b\", &T::b),\n"
                          "        make_column(\"c\", &T::c),\n"
                          "        primary_key(&T::a, &T::b)));");
    REQUIRE(rowid.warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", stored), SourceLocation{1, 32}, 3},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT 'x', b INTEGER, c INTEGER, PRIMARY KEY(a, b)) WITHOUT ROWID")
                .warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", stored), SourceLocation{1, 32}, 3},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT 'x', b INTEGER DEFAULT 5, c REAL DEFAULT 1.5, "
                         "PRIMARY KEY(b, a, b))")
                .warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("b", "int64_t", stored), SourceLocation{1, 55}, 1},
                {kCompositeKeyDefaultMemberWarning("a", "std::string", stored), SourceLocation{1, 32}, 3},
            });
}

// A DEFAULT NULL is left out the same way, and SQLite answers the NULL by whether it enforces NOT
// NULL on the key column: a rowid table takes it, as often as it is given, while a WITHOUT ROWID
// table, a declared NOT NULL and STRICT refuse the first row already. Measured on a live database
// in tests/schema_pipeline_tests.cpp.
TEST_CASE("codegen: CREATE TABLE - a column with a DEFAULT NULL in a table-level key over more columns reports "
          "what SQLite makes of the NULL") {
    const std::string stored =
        ", and the DEFAULT here is NULL: in the database the header was generated from and in one created from the "
        "generated code alike, that INSERT stores NULL rather than the member's value, and SQLite takes every such "
        "row, as a key of a rowid table holds NULL as often as it is given. ";
    const std::string refused =
        ", and the DEFAULT here is NULL: in the database the header was generated from and in one created from the "
        "generated code alike, that INSERT is refused from the first row on (\"NOT NULL constraint failed\"): SQLite "
        "enforces NOT NULL on the key where it is declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm "
        "declares it NOT NULL for the member, which is no optional, in the table it creates. ";
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT NULL, b INTEGER, PRIMARY KEY(a, b))").warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", stored), SourceLocation{1, 32}, 4},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT NULL, b INTEGER, PRIMARY KEY(a, b)) WITHOUT ROWID").warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", refused), SourceLocation{1, 32}, 4},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT NOT NULL DEFAULT NULL, b INTEGER, PRIMARY KEY(a, b))").warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", refused), SourceLocation{1, 41}, 4},
            });
}

// A column of a table-level key over more columns than one is told the same way: a DEFAULT that
// gives NULL as a DEFAULT NULL, and one that may give NULL with both outcomes named. Checked against
// sqlite3 3.51.0 and the pinned sqlite_orm on a live database (tests/schema_pipeline_tests.cpp).
TEST_CASE("codegen: CREATE TABLE - a column with a DEFAULT expression in a table-level key over more columns "
          "reports what SQLite makes of its NULL") {
    const std::string nullStored =
        ", and the DEFAULT here is NULL: in the database the header was generated from and in one created from the "
        "generated code alike, that INSERT stores NULL rather than the member's value, and SQLite takes every such "
        "row, as a key of a rowid table holds NULL as often as it is given. ";
    const std::string orNull =
        ": in the database the header was generated from and in one created from the generated code alike, that "
        "INSERT stores what the column's DEFAULT gives rather than the member's value, which is not told before it "
        "runs. A row whose other key columns repeat those of a row that got the same value is refused as a repeat "
        "of the key (\"UNIQUE constraint failed\"), and where the DEFAULT gives NULL, ";
    const std::string orNullStored =
        orNull + "SQLite takes every such row, as a key of a rowid table holds NULL as often as it is given. ";
    const std::string orNullRefused =
        orNull + "the INSERT is refused (\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on the key where "
                 "it is declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm declares it NOT NULL for the "
                 "member, which is no optional, in the table it creates. ";
    REQUIRE(
        generateFull("CREATE TABLE t (a TEXT DEFAULT (CAST(NULL AS TEXT)), b INTEGER, PRIMARY KEY(a, b))").warnings ==
        std::vector<CodegenWarning>{
            {kCompositeKeyDefaultMemberWarning("a", "std::string", nullStored), SourceLocation{1, 33}, 18},
        });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT (nullif(1, 1)), b INTEGER, PRIMARY KEY(a, b))").warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", orNullStored), SourceLocation{1, 33}, 12},
            });
    REQUIRE(generateFull("CREATE TABLE t (a TEXT DEFAULT (nullif(1, 1)), b INTEGER, PRIMARY KEY(a, b)) WITHOUT ROWID")
                .warnings ==
            std::vector<CodegenWarning>{
                {kCompositeKeyDefaultMemberWarning("a", "std::string", orNullRefused), SourceLocation{1, 33}, 12},
            });
}

// A table that is not generated has no database to be created from it, so there is no alias to
// report beside the reason it was left out.
TEST_CASE("codegen: CREATE TABLE - a key over an INT column of a table left out reports nothing about it") {
    const auto result = generateFull("CREATE TABLE t (a INT PRIMARY KEY, y INTEGER AS (0x10000000000000000) STORED)");
    REQUIRE(result.code == "/* CREATE TABLE t — not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                "STORED generated column 'y' uses 0x10000000000000000, too big for a signed 64-bit integer: "
                "SQLite stores the table but refuses every row written to it, and C++ has no literal for it, "
                "so the table is not generated"});
}

// Two columns spelled the same way are two places, and each is named: what is collapsed is the
// repeated message, not the second column's.
TEST_CASE("codegen: CREATE TABLE - a spelling shared by two key columns is reported for each") {
    const auto result = generateFull("CREATE TABLE t (a TEXT, b TEXT, PRIMARY KEY (a DESC, b DESC))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"DESC on column 'a' of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen",
                                        "DESC on column 'b' of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen"});
}

// What the repeat would cost, read off the pinned sqlite_orm: it writes the name as many times as
// `primary_key(...)` takes it, and a `PRIMARY KEY("a", "a")` is a two-column key over a column the
// stored table holds one place in. Should upstream start collapsing the repeat itself, this case
// goes red and the codegen dedup above becomes redundant rather than wrong.
TEST_CASE("codegen: sqlite_orm writes a repeated table-level PRIMARY KEY column twice") {
    REQUIRE(syncedTableSql(R"(make_column("a", &T::a), make_column("b", &T::b), primary_key(&T::a, &T::a))") ==
            R"(CREATE TABLE "t" ("a" INTEGER NOT NULL, "b" TEXT NOT NULL, PRIMARY KEY("a", "a")))");
}

TEST_CASE("codegen: CREATE TABLE - a COLLATE in a table-level PRIMARY KEY is not generated") {
    const auto result = generateFull("CREATE TABLE t (a TEXT, PRIMARY KEY (a COLLATE NOCASE DESC))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        primary_key(&T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"COLLATE NOCASE on column 'a' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored "
                 "in codegen"},
                {"DESC on column 'a' of a table-level PRIMARY KEY is not supported in sqlite_orm — ignored in "
                 "codegen"},
                {kTableKeyMemberWarning("a", "std::string", false), SourceLocation{1, 17}, 1},
            });
}

// sqlite3 keeps the last of repeated collations, so that is the one the warning names.
TEST_CASE("codegen: CREATE TABLE - a repeated COLLATE in a table-level UNIQUE is reported by its last name") {
    const auto result = generateFull("CREATE TABLE t (a TEXT, UNIQUE (a COLLATE BINARY COLLATE NOCASE))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        sqlite_orm::unique(&T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"COLLATE NOCASE on column 'a' of a table-level UNIQUE is not supported "
                                        "in sqlite_orm — ignored in codegen"});
}

TEST_CASE("codegen: CREATE TABLE - a DESC in a table-level UNIQUE is not generated") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, UNIQUE (a, b DESC))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        sqlite_orm::unique(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"DESC on column 'b' of a table-level UNIQUE is not supported in sqlite_orm "
                                        "— ignored in codegen"});
}

// A key column spelled quoted is named in the message the way every other message names it: by
// the name, not by the quotes it was written with.
TEST_CASE("codegen: CREATE TABLE - a quoted table-level key column is named without its quotes") {
    const auto result = generateFull("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (\"a\" DESC, `b` COLLATE NOCASE), "
                                     "UNIQUE ([a] COLLATE NOCASE, \"b\" DESC))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        primary_key(&T::a, &T::b),\n"
                           "        sqlite_orm::unique(&T::a, &T::b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"DESC on column 'a' of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen",
                                        "COLLATE NOCASE on column 'b' of a table-level PRIMARY KEY is not supported "
                                        "in sqlite_orm — ignored in codegen",
                                        "COLLATE NOCASE on column 'a' of a table-level UNIQUE is not supported in "
                                        "sqlite_orm — ignored in codegen",
                                        "DESC on column 'b' of a table-level UNIQUE is not supported in sqlite_orm "
                                        "— ignored in codegen"});
}

// A key naming a column the table declares nothing of is left out of the generated table whole, so
// the DESC and the COLLATE spelled on it are worth no word of their own: telling that a direction
// was ignored would describe a `primary_key(...)` the user never gets, right next to the line saying
// there is none. A key that survives the resolve keeps saying it, and names the column as the key
// spelled it — the member it resolved to is in the generated code to read.
TEST_CASE("codegen: CREATE TABLE - a dropped table-level key says nothing of its DESC") {
    const std::string table = "struct T {\n"
                              "    std::optional<int64_t> a;\n"
                              "    std::optional<std::string> b;\n"
                              "};\n"
                              "\n"
                              "auto storage = make_storage(\"\",\n"
                              "    make_table(\"t\",\n"
                              "        make_column(\"a\", &T::a),\n"
                              "        make_column(\"b\", &T::b)));";

    const auto primaryKey = generateFull("CREATE TABLE t (a INTEGER, b TEXT, PRIMARY KEY (zz DESC, b COLLATE NOCASE))");
    REQUIRE(primaryKey.code == table);
    REQUIRE(primaryKey.warnings ==
            std::vector<CodegenWarning>{{"the PRIMARY KEY of table t names column 'zz', which the table does not "
                                         "declare: SQLite refuses such a CREATE TABLE, so the generated table has "
                                         "no primary_key()"}});

    const auto unique = generateFull("CREATE TABLE t (a INTEGER, b TEXT, UNIQUE (zz DESC, b))");
    REQUIRE(unique.code == table);
    REQUIRE(unique.warnings ==
            std::vector<CodegenWarning>{{"the UNIQUE constraint of table t names column 'zz', which the table does "
                                         "not declare: SQLite refuses such a CREATE TABLE, so the generated table "
                                         "has no unique()"}});

    const auto resolved = generateFull("CREATE TABLE t (\"Id\" INTEGER, b TEXT, PRIMARY KEY (ID DESC, b))");
    REQUIRE(resolved.code == "struct T {\n"
                             "    std::optional<int64_t> Id;\n"
                             "    std::optional<std::string> b;\n"
                             "};\n"
                             "\n"
                             "auto storage = make_storage(\"\",\n"
                             "    make_table(\"t\",\n"
                             "        make_column(\"Id\", &T::Id),\n"
                             "        make_column(\"b\", &T::b),\n"
                             "        primary_key(&T::Id, &T::b)));");
    REQUIRE(resolved.warnings ==
            std::vector<CodegenWarning>{"DESC on column 'ID' of a table-level PRIMARY KEY is not supported in "
                                        "sqlite_orm — ignored in codegen"});
}

TEST_CASE("codegen: CREATE TABLE - table-level UNIQUE") {
    auto result = generate("CREATE TABLE t (a INTEGER, b TEXT, UNIQUE (a, b))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<std::string> b;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        sqlite_orm::unique(&T::a, &T::b)));");
}

TEST_CASE("codegen: CREATE TABLE - table-level UNIQUE over same-typed columns") {
    auto result = generate("CREATE TABLE t (a INTEGER, b INTEGER, UNIQUE (a, b))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<int64_t> b;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        sqlite_orm::unique(&T::a, &T::b)));");
}

TEST_CASE("codegen: CREATE TABLE - table-level UNIQUE over three columns") {
    auto result = generate("CREATE TABLE t (a INTEGER, b INTEGER, c INTEGER, UNIQUE (a, b, c))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<int64_t> b;\n"
                      "    std::optional<int64_t> c;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        make_column(\"c\", &T::c),\n"
                      "        sqlite_orm::unique(&T::a, &T::b, &T::c)));");
}

TEST_CASE("codegen: CREATE TABLE - table-level CHECK") {
    auto result = generate("CREATE TABLE t (a INTEGER, CHECK (a > 0))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        check(c(&T::a) > 0)));");
}

TEST_CASE("codegen: CREATE TABLE - mixed table-level constraints") {
    auto result = generate("CREATE TABLE t (a INTEGER, b TEXT, c INTEGER, "
                           "PRIMARY KEY (a, b), UNIQUE (b, c), CHECK (a > 0), "
                           "FOREIGN KEY (c) REFERENCES other(id))");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<std::string> b;\n"
                      "    std::optional<int64_t> c;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        make_column(\"c\", &T::c),\n"
                      "        foreign_key(&T::c).references(&Other::id),\n"
                      "        primary_key(&T::a, &T::b),\n"
                      "        sqlite_orm::unique(&T::b, &T::c),\n"
                      "        check(c(&T::a) > 0)));");
}

// SQLite matches a column name written in a table constraint against the declared columns ignoring
// case and quotes, so every constraint below is over the one column the table has, and SQLite takes
// all five statements (checked against sqlite3 3.51.0). The member the constraint has to be written
// as is named after the declaration, not after the constraint's own spelling: before it was resolved
// there, each of these generated a member pointer into a member the struct never declared — a header
// that does not compile, handed out at exit 0 and without a warning.
TEST_CASE("codegen: CREATE TABLE - a table PRIMARY KEY naming its column in another case") {
    auto result = generateFull("CREATE TABLE t (\"Id\" INTEGER, v TEXT, PRIMARY KEY(ID))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> Id;\n"
                           "    std::optional<std::string> v;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"Id\", &T::Id),\n"
                           "        make_column(\"v\", &T::v),\n"
                           "        primary_key(&T::Id)));");
    REQUIRE(result.warnings.empty());
}

TEST_CASE("codegen: CREATE TABLE - a table UNIQUE naming its column in brackets") {
    auto result = generateFull("CREATE TABLE t (\"Id\" INTEGER, v TEXT, UNIQUE([id]))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> Id;\n"
                           "    std::optional<std::string> v;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"Id\", &T::Id),\n"
                           "        make_column(\"v\", &T::v),\n"
                           "        sqlite_orm::unique(&T::Id)));");
    REQUIRE(result.warnings.empty());
}

// Both sides of the key are resolved: the column of this table against its declarations, the column
// of the referenced one against the declarations `o` was registered with.
TEST_CASE("codegen: CREATE TABLE - a table FOREIGN KEY naming both columns in another case") {
    auto result = generateLastOfBatch("CREATE TABLE o (\"k\" INTEGER PRIMARY KEY);"
                                      "CREATE TABLE t (\"Id\" INTEGER, v TEXT, FOREIGN KEY(ID) REFERENCES o(K));");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> Id;\n"
                           "    std::optional<std::string> v;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"Id\", &T::Id),\n"
                           "        make_column(\"v\", &T::v),\n"
                           "        foreign_key(&T::Id).references(&O::k)));");
    REQUIRE(result.warnings.empty());
}

// A key naming a column its parent does not declare is taken by sqlite3 3.51.0 — the CREATE TABLE
// and, with PRAGMA foreign_keys=OFF, the INSERT too — and reported as `foreign key mismatch` once the
// key is enforced. It used to come out as `references(&O::nope)`, a member `O` does not have, at exit
// 0 and without a warning.
TEST_CASE("codegen: CREATE TABLE - a FOREIGN KEY naming a column its parent does not declare") {
    const std::string expected = "struct T {\n"
                                 "    std::optional<int64_t> a;\n"
                                 "};\n"
                                 "\n"
                                 "auto storage = make_storage(\"\",\n"
                                 "    make_table(\"t\",\n"
                                 "        make_column(\"a\", &T::a)));";

    auto tableLevel = generateLastOfBatch("CREATE TABLE o (k INT PRIMARY KEY);"
                                          "CREATE TABLE t (a INT, FOREIGN KEY(a) REFERENCES o(nope));");
    REQUIRE(tableLevel.code == expected);
    REQUIRE(tableLevel.warnings ==
            std::vector<CodegenWarning>{{"table-level foreign key on column 'a' references o(nope), a column o does "
                                         "not declare (SQLite reports a foreign key mismatch once the key is "
                                         "enforced), so the generated table has no foreign_key()"}});

    auto columnLevel = generateLastOfBatch("CREATE TABLE o (k INT PRIMARY KEY);"
                                           "CREATE TABLE t (a INT REFERENCES o(\"nope\"));");
    REQUIRE(columnLevel.code == expected);
    REQUIRE(columnLevel.warnings ==
            std::vector<CodegenWarning>{{"foreign key on column 'a' references o(nope), a column o does not declare "
                                         "(SQLite reports a foreign key mismatch once the key is enforced), so the "
                                         "generated table has no foreign_key()"}});
}

// The table being declared is a parent whose columns are known as well.
TEST_CASE("codegen: CREATE TABLE - a FOREIGN KEY back into the table naming a column it does not declare") {
    auto result = generateFull("CREATE TABLE t (a INTEGER PRIMARY KEY, p INTEGER REFERENCES t(nope))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> p;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, primary_key()),\n"
                           "        make_column(\"p\", &T::p)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"foreign key on column 'p' references t(nope), a column t does not declare "
                                         "(SQLite reports a foreign key mismatch once the key is enforced), so the "
                                         "generated table has no foreign_key()"}});
}

TEST_CASE("codegen: CREATE TABLE - a table CHECK naming its column in another case") {
    auto result = generateFull("CREATE TABLE t (\"Id\" INTEGER, v TEXT, CHECK(ID > 0))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> Id;\n"
                           "    std::optional<std::string> v;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"Id\", &T::Id),\n"
                           "        make_column(\"v\", &T::v),\n"
                           "        check(c(&T::Id) > 0)));");
    REQUIRE(result.warnings.empty());
}

// A CHECK may qualify the column with the table it is declared on, and a column constraint holds the
// same kind of expression as a table one — both reach the same resolver.
TEST_CASE("codegen: CREATE TABLE - a qualified CHECK naming its column in another case") {
    auto result = generateFull("CREATE TABLE t (\"Id\" INTEGER CHECK(t.ID > 0), g INTEGER AS (ID + 1))");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> Id;\n"
                           "    std::optional<int64_t> g;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"Id\", &T::Id, check(c(&T::Id) > 0)),\n"
                           "        make_column(\"g\", &T::g, as(c(&T::Id) + 1))));");
    REQUIRE(result.warnings.empty());
}

// The other end of the resolution: a name no declaration answers. SQLite refuses every one of these
// CREATE TABLE statements — "no such column: zz", and "unknown column \"zz\" in foreign key
// definition" for the key (checked against sqlite3 3.51.0) — so there is no member to point at and
// the constraint is left out with a warning rather than generated into a header that cannot be built.
TEST_CASE("codegen: CREATE TABLE - a table constraint over a column the table does not declare") {
    auto primaryKey = generateFull("CREATE TABLE t (a INTEGER, PRIMARY KEY(zz))");
    REQUIRE(primaryKey.code == "struct T {\n"
                               "    std::optional<int64_t> a;\n"
                               "};\n"
                               "\n"
                               "auto storage = make_storage(\"\",\n"
                               "    make_table(\"t\",\n"
                               "        make_column(\"a\", &T::a)));");
    REQUIRE(primaryKey.warnings ==
            std::vector<CodegenWarning>{{"the PRIMARY KEY of table t names column 'zz', which the table does not "
                                         "declare: SQLite refuses such a CREATE TABLE, so the generated table has "
                                         "no primary_key()"}});

    auto unique = generateFull("CREATE TABLE t (a INTEGER, UNIQUE(zz))");
    REQUIRE(unique.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a)));");
    REQUIRE(unique.warnings ==
            std::vector<CodegenWarning>{{"the UNIQUE constraint of table t names column 'zz', which the table does "
                                         "not declare: SQLite refuses such a CREATE TABLE, so the generated table "
                                         "has no unique()"}});

    auto foreignKey = generateFull("CREATE TABLE t (a INTEGER, FOREIGN KEY(zz) REFERENCES o(k))");
    REQUIRE(foreignKey.code == "struct T {\n"
                               "    std::optional<int64_t> a;\n"
                               "};\n"
                               "\n"
                               "auto storage = make_storage(\"\",\n"
                               "    make_table(\"t\",\n"
                               "        make_column(\"a\", &T::a)));");
    REQUIRE(foreignKey.warnings ==
            std::vector<CodegenWarning>{{"the FOREIGN KEY of table t names column 'zz', which the table does not "
                                         "declare: SQLite refuses such a CREATE TABLE, so the generated table has "
                                         "no foreign_key()"}});

    auto check = generateFull("CREATE TABLE t (a INTEGER, CHECK(zz > 0))");
    REQUIRE(check.code == "struct T {\n"
                          "    std::optional<int64_t> a;\n"
                          "};\n"
                          "\n"
                          "auto storage = make_storage(\"\",\n"
                          "    make_table(\"t\",\n"
                          "        make_column(\"a\", &T::a)));");
    REQUIRE(check.warnings ==
            std::vector<CodegenWarning>{{"the CHECK constraint of table t names column 'zz', which the table does "
                                         "not declare: SQLite refuses such a CREATE TABLE, so the generated table "
                                         "has no check()"}});
}

// A generated column that lost its `as(...)` would be an ordinary column, which is a table SQLite
// does not have, so the table is left out whole — the same answer a STORED generated column holding
// a hex literal past the int64 range gets.
TEST_CASE("codegen: CREATE TABLE - a column constraint over a column the table does not declare") {
    auto columnCheck = generateFull("CREATE TABLE t (a INTEGER CHECK(zz > 0))");
    REQUIRE(columnCheck.code == "struct T {\n"
                                "    std::optional<int64_t> a;\n"
                                "};\n"
                                "\n"
                                "auto storage = make_storage(\"\",\n"
                                "    make_table(\"t\",\n"
                                "        make_column(\"a\", &T::a)));");
    REQUIRE(columnCheck.warnings ==
            std::vector<CodegenWarning>{{"the CHECK on column 'a' of table t names column 'zz', which the table does "
                                         "not declare: SQLite refuses such a CREATE TABLE, so the generated column "
                                         "has no check()"}});

    auto generated = generateFull("CREATE TABLE t (a INTEGER, g INTEGER AS (zz + 1))");
    REQUIRE(generated.code == "/* CREATE TABLE t \xe2\x80\x94 not supported for sqlite_orm */");
    REQUIRE(generated.warnings ==
            std::vector<CodegenWarning>{{"generated column 'g' of table t names column 'zz', which the table does "
                                         "not declare: SQLite refuses such a CREATE TABLE, so the table is not "
                                         "generated"}});
}

// A key back into the table's own primary key names no column of the parent, so the member it
// references is the one that key stands over — and that key spells its column the way its own
// constraint was written. sqlite3 3.51.0 takes both statements and enforces the key with PRAGMA
// foreign_keys=ON. Written from the constraint's spelling, the two came out as `references(&T::ID)`
// beside `primary_key(&T::Id)`: one column of one table written as two different members.
TEST_CASE("codegen: CREATE TABLE - a FOREIGN KEY into a table key naming its column in another case") {
    const std::string expected = "struct T {\n"
                                 "    std::optional<int64_t> Id;\n"
                                 "    std::optional<std::string> v;\n"
                                 "};\n"
                                 "\n"
                                 "auto storage = make_storage(\"\",\n"
                                 "    make_table(\"t\",\n"
                                 "        make_column(\"Id\", &T::Id),\n"
                                 "        make_column(\"v\", &T::v),\n"
                                 "        foreign_key(&T::v).references(&T::Id),\n"
                                 "        primary_key(&T::Id)));";

    auto tableLevel = generateFull("CREATE TABLE t (\"Id\" INTEGER, v TEXT, PRIMARY KEY(ID), "
                                   "FOREIGN KEY(v) REFERENCES t)");
    REQUIRE(tableLevel.code == expected);
    REQUIRE(tableLevel.warnings.empty());

    auto columnLevel = generateFull("CREATE TABLE t (\"Id\" INTEGER, v TEXT REFERENCES t, PRIMARY KEY(ID))");
    REQUIRE(columnLevel.code == expected);
    REQUIRE(columnLevel.warnings.empty());
}

// A key naming no column of its parent stands for the parent's PRIMARY KEY, which only the parent's
// columns tell. A statement generated on its own knows nothing of a parent other than itself, and
// the key used to be written into the member named after the child's own column —
// `references(&Users::user_id)`, a member `Users` has no reason to declare.
TEST_CASE("codegen: CREATE TABLE - a key naming no column of a parent whose columns are unknown") {
    const std::string expected = "struct Posts {\n"
                                 "    std::optional<int64_t> user_id;\n"
                                 "};\n"
                                 "\n"
                                 "auto storage = make_storage(\"\",\n"
                                 "    make_table(\"posts\",\n"
                                 "        make_column(\"user_id\", &Posts::user_id)));";

    auto columnLevel = generateFull("CREATE TABLE posts (user_id INTEGER REFERENCES users)");
    REQUIRE(columnLevel.code == expected);
    REQUIRE(columnLevel.warnings ==
            std::vector<CodegenWarning>{{"foreign key on column 'user_id' references users without naming a "
                                         "column, and the columns of users are not known, so the generated table "
                                         "has no foreign_key()"}});

    auto tableLevel = generateFull("CREATE TABLE posts (user_id INTEGER, FOREIGN KEY(user_id) REFERENCES users)");
    REQUIRE(tableLevel.code == expected);
    REQUIRE(tableLevel.warnings ==
            std::vector<CodegenWarning>{{"table-level foreign key on column 'user_id' references users without "
                                         "naming a column, and the columns of users are not known, so the "
                                         "generated table has no foreign_key()"}});
}

// A key back into the table being declared names no column of a table with no PRIMARY KEY: sqlite3
// 3.51.0 creates it and reports `foreign key mismatch` once the key is enforced. It used to come out
// as `references(&T::p)`, the key's own column standing for a parent key the table does not have.
TEST_CASE("codegen: CREATE TABLE - a key naming no column back into a table with no PRIMARY KEY") {
    auto result = generateFull("CREATE TABLE t (a INTEGER, p INTEGER REFERENCES t)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> p;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"p\", &T::p)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"foreign key on column 'p' references t without naming a column, and t "
                                         "has no PRIMARY KEY for it to stand for (SQLite reports a foreign key "
                                         "mismatch), so the generated table has no foreign_key()"}});
}

// `rowid`, `oid` and `_rowid_` are the implicit row id of a rowid table rather than a column it
// declares, and what SQLite does with a constraint over one depends on the constraint and on the
// table: sqlite3 3.51.0 takes `CHECK(rowid > 0)` on a rowid table, refuses it on a WITHOUT ROWID one
// ("no such column: rowid"), and refuses `PRIMARY KEY(rowid)` and a generated column over `rowid`
// either way. So the warning speaks for sqlite_orm, which maps no member onto a row id the table
// never declared, and says nothing about the statement SQLite was handed.
TEST_CASE("codegen: CREATE TABLE - a constraint over the implicit row id") {
    const std::string table = "struct T {\n"
                              "    std::optional<int64_t> a;\n"
                              "};\n"
                              "\n"
                              "auto storage = make_storage(\"\",\n"
                              "    make_table(\"t\",\n"
                              "        make_column(\"a\", &T::a)));";

    auto tableCheck = generateFull("CREATE TABLE t (a INTEGER, CHECK(rowid > 0))");
    REQUIRE(tableCheck.code == table);
    REQUIRE(tableCheck.warnings ==
            std::vector<CodegenWarning>{{"the CHECK constraint of table t names column 'rowid', which the table does "
                                         "not declare: sqlite_orm maps no member onto the implicit row id, so the "
                                         "generated table has no check()"}});

    auto columnCheck = generateFull("CREATE TABLE t (a INTEGER CHECK(_rowid_ > 0))");
    REQUIRE(columnCheck.code == table);
    REQUIRE(columnCheck.warnings ==
            std::vector<CodegenWarning>{{"the CHECK on column 'a' of table t names column '_rowid_', which the table "
                                         "does not declare: sqlite_orm maps no member onto the implicit row id, so "
                                         "the generated column has no check()"}});

    auto primaryKey = generateFull("CREATE TABLE t (a INTEGER, PRIMARY KEY(oid))");
    REQUIRE(primaryKey.code == table);
    REQUIRE(primaryKey.warnings ==
            std::vector<CodegenWarning>{{"the PRIMARY KEY of table t names column 'oid', which the table does not "
                                         "declare: sqlite_orm maps no member onto the implicit row id, so the "
                                         "generated table has no primary_key()"}});
}

// SQLite reads a double-quoted name as a string only where the name resolves to nothing at all, and
// a CHECK of a rowid table resolves all three row id names: sqlite3 3.51.0 answers `CHECK("rowid" =
// 1)` there with the row id itself, not with the string 'rowid' (measured with
// `CHECK(typeof("rowid") = 'integer')`, which takes the insert). Everywhere else in a table
// declaration the double quotes do carry the misfeature — a CHECK of a WITHOUT ROWID table and a
// generated column read the same name as a string and take the statement, while the bare spelling is
// refused ("no such column: rowid") — and a PRIMARY KEY, a UNIQUE or a foreign key column list is
// refused in both spellings. Written as the string, `CHECK("rowid" = 1)` generated
// `check(c("rowid") == 1)`, which syncs as `CHECK ('rowid' = 1)`: a table no row can be written to,
// silently and without a warning.
TEST_CASE("codegen: CREATE TABLE - a double-quoted implicit row id") {
    const std::string table = "struct T {\n"
                              "    std::optional<int64_t> a;\n"
                              "};\n"
                              "\n"
                              "auto storage = make_storage(\"\",\n"
                              "    make_table(\"t\",\n"
                              "        make_column(\"a\", &T::a)));";

    for (const std::string& name: {std::string("rowid"), std::string("oid"), std::string("_rowid_")}) {
        auto tableCheck = generateFull("CREATE TABLE t (a INTEGER, CHECK(\"" + name + "\" = 1))");
        REQUIRE(tableCheck.code == table);
        REQUIRE(tableCheck.warnings ==
                std::vector<CodegenWarning>{{"the CHECK constraint of table t names column '" + name +
                                             "', which the table does not declare: sqlite_orm maps no member onto "
                                             "the implicit row id, so the generated table has no check()"}});

        auto columnCheck = generateFull("CREATE TABLE t (a INTEGER CHECK(\"" + name + "\" = 1))");
        REQUIRE(columnCheck.code == table);
        REQUIRE(columnCheck.warnings ==
                std::vector<CodegenWarning>{{"the CHECK on column 'a' of table t names column '" + name +
                                             "', which the table does not declare: sqlite_orm maps no member onto "
                                             "the implicit row id, so the generated column has no check()"}});

        auto primaryKey = generateFull("CREATE TABLE t (a INTEGER, PRIMARY KEY(\"" + name + "\"))");
        REQUIRE(primaryKey.code == table);
        REQUIRE(primaryKey.warnings ==
                std::vector<CodegenWarning>{{"the PRIMARY KEY of table t names column '" + name +
                                             "', which the table does not declare: sqlite_orm maps no member onto "
                                             "the implicit row id, so the generated table has no primary_key()"}});

        auto unique = generateFull("CREATE TABLE t (a INTEGER, UNIQUE(\"" + name + "\"))");
        REQUIRE(unique.code == table);
        REQUIRE(unique.warnings ==
                std::vector<CodegenWarning>{{"the UNIQUE constraint of table t names column '" + name +
                                             "', which the table does not declare: sqlite_orm maps no member onto "
                                             "the implicit row id, so the generated table has no unique()"}});

        auto foreignKey = generateFull("CREATE TABLE t (a INTEGER, FOREIGN KEY(\"" + name + "\") REFERENCES o(k))");
        REQUIRE(foreignKey.code == table);
        REQUIRE(foreignKey.warnings ==
                std::vector<CodegenWarning>{{"the FOREIGN KEY of table t names column '" + name +
                                             "', which the table does not declare: sqlite_orm maps no member onto "
                                             "the implicit row id, so the generated table has no foreign_key()"}});

        // A WITHOUT ROWID table has no row id for the name to stand for, so the double quotes make it
        // the string SQLite takes it for, and the generated column reads it as one on either table.
        auto withoutRowid =
            generateFull("CREATE TABLE t (a INTEGER PRIMARY KEY, CHECK(\"" + name + "\" = 1)) WITHOUT ROWID");
        REQUIRE(withoutRowid.code == "struct T {\n"
                                     "    int64_t a = 0;\n"
                                     "};\n"
                                     "\n"
                                     "auto storage = make_storage(\"\",\n"
                                     "    make_table(\"t\",\n"
                                     "        make_column(\"a\", &T::a, primary_key()),\n"
                                     "        check(c(\"" +
                                         name + "\") == 1)).without_rowid());");
        REQUIRE(withoutRowid.warnings.empty());

        auto generated = generateFull("CREATE TABLE t (a INTEGER, g TEXT AS (\"" + name + "\"))");
        REQUIRE(generated.code == "struct T {\n"
                                  "    std::optional<int64_t> a;\n"
                                  "    std::optional<std::string> g;\n"
                                  "};\n"
                                  "\n"
                                  "auto storage = make_storage(\"\",\n"
                                  "    make_table(\"t\",\n"
                                  "        make_column(\"a\", &T::a),\n"
                                  "        make_column(\"g\", &T::g, as(\"" +
                                      name + "\"))));");
        REQUIRE(generated.warnings.empty());
    }

    // A column of that name is a column like any other, and SQLite resolves the name to it rather
    // than to the row id — so it is written as the member the declaration produced.
    auto declared = generateFull("CREATE TABLE t (\"RowId\" INTEGER, CHECK(\"rowid\" = 1))");
    REQUIRE(declared.code == "struct T {\n"
                             "    std::optional<int64_t> RowId;\n"
                             "};\n"
                             "\n"
                             "auto storage = make_storage(\"\",\n"
                             "    make_table(\"t\",\n"
                             "        make_column(\"RowId\", &T::RowId),\n"
                             "        check(c(&T::RowId) == 1)));");
    REQUIRE(declared.warnings.empty());
}

// A DEFAULT written without parentheses is a literal value and not an expression, so an identifier
// standing there names no column: SQLite reads it as a string in every spelling, and stores it even
// beside a column of that very name. sqlite3 3.51.0 stores 'A' for the first column below, 'abc'
// for the second and 'a"b', 'x y' and 'q' for the rest; before the parser read the term as the
// string it is, each of them generated `default_value(&T::…)` — a member pointer where a string
// belongs, and for `DEFAULT A` beside a column `"a"` one that compiles.
TEST_CASE("codegen: CREATE TABLE - an identifier in a DEFAULT without parentheses is a string") {
    auto result = generateFull("CREATE TABLE t (\"a\" INT, b TEXT DEFAULT A, c TEXT DEFAULT abc, "
                               "d TEXT DEFAULT \"a\"\"b\", e TEXT DEFAULT [x y], f TEXT DEFAULT `q`)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "    std::optional<std::string> c;\n"
                           "    std::optional<std::string> d;\n"
                           "    std::optional<std::string> e;\n"
                           "    std::optional<std::string> f;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b, default_value(\"A\")),\n"
                           "        make_column(\"c\", &T::c, default_value(\"abc\")),\n"
                           "        make_column(\"d\", &T::d, default_value(\"a\\\"b\")),\n"
                           "        make_column(\"e\", &T::e, default_value(\"x y\")),\n"
                           "        make_column(\"f\", &T::f, default_value(\"q\"))));");
    REQUIRE(result.warnings.empty());
}

// The other side of the same fork: a parenthesized DEFAULT is an expression, and an expression
// DEFAULT has to be constant, so sqlite3 3.51.0 refuses every column reference written in one
// ("default value of column [b] is not constant") — whichever spelling it takes, and whether or not
// the table declares a column of that name. There is no member to write it from either way.
TEST_CASE("codegen: CREATE TABLE - a parenthesized DEFAULT over a column") {
    const std::string table = "struct T {\n"
                              "    std::optional<int64_t> a;\n"
                              "    std::optional<int64_t> b;\n"
                              "};\n"
                              "\n"
                              "auto storage = make_storage(\"\",\n"
                              "    make_table(\"t\",\n"
                              "        make_column(\"a\", &T::a),\n"
                              "        make_column(\"b\", &T::b)));";

    auto undeclared = generateFull("CREATE TABLE t (a INTEGER, b INTEGER DEFAULT (zz))");
    REQUIRE(undeclared.code == table);
    REQUIRE(undeclared.warnings ==
            std::vector<CodegenWarning>{{"the DEFAULT of column 'b' of table t names column 'zz': SQLite refuses a "
                                         "DEFAULT that is not constant (\"default value of column [b] is not "
                                         "constant\"), so the generated column has no default_value()"}});

    auto declared = generateFull("CREATE TABLE t (\"a\" INTEGER, b INTEGER DEFAULT (A))");
    REQUIRE(declared.code == table);
    REQUIRE(declared.warnings ==
            std::vector<CodegenWarning>{{"the DEFAULT of column 'b' of table t names column 'A': SQLite refuses a "
                                         "DEFAULT that is not constant (\"default value of column [b] is not "
                                         "constant\"), so the generated column has no default_value()"}});
}

// SQLite reads a double-quoted name that no column of the table answers as a string literal instead
// of refusing the statement — its "double-quoted string" misfeature — and takes every CHECK and
// generated column below, computing 'a' || 'zz' for the generated one (checked against sqlite3
// 3.51.0). Before the clause told the two apart, all three lost the constraint and the generated
// one lost the whole table, and the warning said SQLite had refused a statement it takes.
TEST_CASE("codegen: CREATE TABLE - a double-quoted string in a CHECK or a generated column") {
    auto tableCheck = generateFull("CREATE TABLE t (\"V\" TEXT, CHECK(\"V\" <> \"zz\"), CHECK(\"v\" <> \"a\"\"b\"))");
    REQUIRE(tableCheck.code == "struct T {\n"
                               "    std::optional<std::string> V;\n"
                               "};\n"
                               "\n"
                               "auto storage = make_storage(\"\",\n"
                               "    make_table(\"t\",\n"
                               "        make_column(\"V\", &T::V),\n"
                               "        check(c(&T::V) != \"zz\"),\n"
                               "        check(c(&T::V) != \"a\\\"b\")));");
    REQUIRE(tableCheck.warnings.empty());

    auto columnCheck = generateFull("CREATE TABLE t (v TEXT CHECK(v <> \"zz\"))");
    REQUIRE(columnCheck.code == "struct T {\n"
                                "    std::optional<std::string> v;\n"
                                "};\n"
                                "\n"
                                "auto storage = make_storage(\"\",\n"
                                "    make_table(\"t\",\n"
                                "        make_column(\"v\", &T::v, check(c(&T::v) != \"zz\"))));");
    REQUIRE(columnCheck.warnings.empty());

    auto generated = generateFull("CREATE TABLE t (v TEXT, g TEXT AS (v || \"zz\"))");
    REQUIRE(generated.code == "struct T {\n"
                              "    std::optional<std::string> v;\n"
                              "    std::optional<std::string> g;\n"
                              "};\n"
                              "\n"
                              "auto storage = make_storage(\"\",\n"
                              "    make_table(\"t\",\n"
                              "        make_column(\"v\", &T::v),\n"
                              "        make_column(\"g\", &T::g, as(c(&T::v) || \"zz\"))));");
    REQUIRE(generated.warnings.empty());
}

// Only the double quote carries that misfeature. sqlite3 3.51.0 refuses the same name written bare,
// in backticks or in brackets ("no such column: zz"), and refuses a qualified double-quoted one
// ("no such column: t.zz") — so those stay the constraint SQLite has no column for, and the warning
// that says as much stays true.
TEST_CASE("codegen: CREATE TABLE - a name no column answers written any other way") {
    const std::string table = "struct T {\n"
                              "    std::optional<std::string> v;\n"
                              "};\n"
                              "\n"
                              "auto storage = make_storage(\"\",\n"
                              "    make_table(\"t\",\n"
                              "        make_column(\"v\", &T::v)));";
    const std::vector<CodegenWarning> warnings{
        {"the CHECK constraint of table t names column 'zz', which the table does not declare: SQLite refuses such "
         "a CREATE TABLE, so the generated table has no check()"}};

    for (const std::string& expression:
         {std::string("v <> zz"), std::string("v <> `zz`"), std::string("v <> [zz]"), std::string("t.\"zz\" <> v")}) {
        auto result = generateFull("CREATE TABLE t (v TEXT, CHECK(" + expression + "))");
        REQUIRE(result.code == table);
        REQUIRE(result.warnings == warnings);
    }
}

// A WITHOUT ROWID table has no row id to fall back on, so one whose only PRIMARY KEY was left out
// has nothing left to identify a row by: the mapping would compile and the CREATE TABLE sync_schema
// runs from it is one sqlite3 3.51.0 refuses ("PRIMARY KEY missing on table t"). It is left out
// whole instead, the same answer a generated column that lost its `as(...)` gets.
TEST_CASE("codegen: CREATE TABLE - WITHOUT ROWID whose PRIMARY KEY was left out") {
    auto result = generateFull("CREATE TABLE t (a INTEGER, PRIMARY KEY(zz)) WITHOUT ROWID");
    REQUIRE(result.code == "/* CREATE TABLE t \xe2\x80\x94 not supported for sqlite_orm */");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{{"the PRIMARY KEY of table t names column 'zz', which the table does not "
                                         "declare: SQLite refuses such a CREATE TABLE, so the generated table has "
                                         "no primary_key()"},
                                        {"table t is WITHOUT ROWID and the PRIMARY KEY it declares was left out, so "
                                         "the table is not generated"}});
}

// A CHECK qualified with a table other than the one it is declared on is that other table's column,
// and is written as that table declares it rather than as this one does — the declarations of the
// table being generated answer for its own name only. sqlite3 3.51.0 refuses such a CREATE TABLE
// ("no such column: o.k"), so there is no valid statement behind this shape; the member written
// stays the one `o` declares rather than a member of `O` picked from `t`'s columns.
TEST_CASE("codegen: CREATE TABLE - a CHECK qualified with another table") {
    auto result = generateLastOfBatch("CREATE TABLE o (\"K\" INTEGER);"
                                      "CREATE TABLE t (a INTEGER, CHECK(o.k > 0));");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        check(c(&O::K) > 0)));");
    REQUIRE(result.warnings.empty());
}

TEST_CASE("codegen: CREATE TABLE - WITHOUT ROWID") {
    auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT NOT NULL) WITHOUT ROWID");
    REQUIRE(result == "struct T {\n"
                      "    int64_t id = 0;\n"
                      "    std::string name;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key()),\n"
                      "        make_column(\"name\", &T::name)).without_rowid());");
}

// SQLite leaves a PRIMARY KEY column of a rowid table nullable — `PRAGMA table_info` reports
// `notnull = 0` for it, and an INTEGER PRIMARY KEY turns an inserted NULL into the next rowid — so
// the member it is mapped to is an optional like any other column the schema does not declare NOT
// NULL. A member that promised more would make sqlite_orm emit `NOT NULL` and `sync_schema()` drop
// the user's table to rebuild it.
TEST_CASE("codegen: CREATE TABLE - a table-level PRIMARY KEY leaves its columns nullable") {
    const auto result = generate("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY(a, b));");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> a;\n"
                      "    std::optional<int64_t> b;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        primary_key(&T::a, &T::b)));");
}

// A WITHOUT ROWID table is where SQLite documents the other answer: its PRIMARY KEY columns are
// implicitly NOT NULL, the pragma reports `notnull = 1` for them, and the members follow.
TEST_CASE("codegen: CREATE TABLE - a table-level PRIMARY KEY of a WITHOUT ROWID table is NOT NULL") {
    const auto result = generate("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY(a, b)) WITHOUT ROWID;");
    REQUIRE(result == "struct T {\n"
                      "    int64_t a = 0;\n"
                      "    int64_t b = 0;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        primary_key(&T::a, &T::b)).without_rowid());");
}

// A STRICT table is the other place SQLite makes a key implicitly NOT NULL — the pragma reports
// `notnull = 1` for every PRIMARY KEY column of one. Checked against sqlite3 3.51.0 and 3.45.1.
TEST_CASE("codegen: CREATE TABLE - a PRIMARY KEY of a STRICT table is NOT NULL") {
    const auto result = generate("CREATE TABLE t (id TEXT PRIMARY KEY, v TEXT) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    std::string id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key()),\n"
                      "        make_column(\"v\", &T::v)));");
}

TEST_CASE("codegen: CREATE TABLE - a table-level PRIMARY KEY of a STRICT table is NOT NULL") {
    const auto result = generate("CREATE TABLE t (a TEXT, b INT, PRIMARY KEY(a, b)) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    std::string a;\n"
                      "    int64_t b = 0;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"a\", &T::a),\n"
                      "        make_column(\"b\", &T::b),\n"
                      "        primary_key(&T::a, &T::b)));");
}

// The rowid alias is the one PRIMARY KEY a STRICT table leaves nullable: the column is the rowid
// itself, so SQLite goes on turning an inserted NULL into the next rowid and reports
// `notnull = 0`.
TEST_CASE("codegen: CREATE TABLE - the rowid alias of a STRICT table stays nullable") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key()),\n"
                      "        make_column(\"v\", &T::v)));");
}

// The alias is a matter of spelling, and these are the spellings that miss it: an ASC keeps the
// alias, a DESC on the column takes it away, and the declared type has to be INTEGER exactly —
// `INT PRIMARY KEY` is an ordinary column with a rowid of its own behind it.
TEST_CASE("codegen: CREATE TABLE - a DESC PRIMARY KEY of a STRICT table is no alias") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY DESC, v TEXT) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    int64_t id = 0;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().desc()),\n"
                      "        make_column(\"v\", &T::v)));");
}

TEST_CASE("codegen: CREATE TABLE - an ASC PRIMARY KEY of a STRICT table is still the alias") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY ASC, v TEXT) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().asc()),\n"
                      "        make_column(\"v\", &T::v)));");
}

// The direction is not only what tells the alias from an ordinary column, it is part of the key
// sqlite_orm has to write back: `primary_key().desc()` serializes as `PRIMARY KEY DESC`.
TEST_CASE("codegen: CREATE TABLE - a column-level PRIMARY KEY keeps its DESC") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY DESC, v TEXT);");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().desc()),\n"
                      "        make_column(\"v\", &T::v)));");
}

TEST_CASE("codegen: CREATE TABLE - a column-level PRIMARY KEY keeps its ASC") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY ASC, v TEXT);");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().asc()),\n"
                      "        make_column(\"v\", &T::v)));");
}

// The direction comes before the conflict clause, the order SQLite spells the column constraint
// in — `PRIMARY KEY ON CONFLICT REPLACE DESC` is a syntax error there.
TEST_CASE("codegen: CREATE TABLE - a DESC PRIMARY KEY with a conflict clause") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY DESC ON CONFLICT REPLACE, v TEXT);");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().desc().on_conflict_replace()),\n"
                      "        make_column(\"v\", &T::v)));");
}

// AUTOINCREMENT stays last: it is the one step that leaves `primary_key_t` behind for
// `primary_key_with_autoincrement`, which has no direction to set afterwards. SQLite takes this
// spelling and refuses the DESC one — `AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY`.
TEST_CASE("codegen: CREATE TABLE - an ASC PRIMARY KEY with AUTOINCREMENT") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY ASC AUTOINCREMENT, v TEXT);");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key().asc().autoincrement()),\n"
                      "        make_column(\"v\", &T::v)));");
}

TEST_CASE("codegen: CREATE TABLE - an INT PRIMARY KEY of a STRICT table is no alias") {
    const auto result = generate("CREATE TABLE t (id INT PRIMARY KEY, v TEXT) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    int64_t id = 0;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key()),\n"
                      "        make_column(\"v\", &T::v)));");
}

// Spelled on the table, a single INTEGER column is the alias just the same.
TEST_CASE("codegen: CREATE TABLE - a table-level key over one INTEGER column is the alias") {
    const auto result = generate("CREATE TABLE t (id INTEGER, v TEXT, PRIMARY KEY(id)) STRICT;");
    REQUIRE(result == "struct T {\n"
                      "    std::optional<int64_t> id;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id),\n"
                      "        make_column(\"v\", &T::v),\n"
                      "        primary_key(&T::id)));");
}

// WITHOUT ROWID leaves no rowid to alias, so the exception does not apply and the key is NOT NULL.
TEST_CASE("codegen: CREATE TABLE - a STRICT WITHOUT ROWID table has no alias to spare") {
    const auto result = generate("CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT) STRICT, WITHOUT ROWID;");
    REQUIRE(result == "struct T {\n"
                      "    int64_t id = 0;\n"
                      "    std::optional<std::string> v;\n"
                      "};\n"
                      "\n"
                      "auto storage = make_storage(\"\",\n"
                      "    make_table(\"t\",\n"
                      "        make_column(\"id\", &T::id, primary_key()),\n"
                      "        make_column(\"v\", &T::v)).without_rowid());");
}

// ANY is a datatype of STRICT tables, and it is the one type name that is not an affinity: the
// column takes a value of any storage class and stores it as it came. The affinity rule has
// nothing for the name and falls through to NUMERIC, so `ANY` used to map to `double` and read
// every text and blob in the column back as 0, silently — see the round-trip case in
// schema_pipeline_tests. `std::vector<char>` is the one mapped type whose extractor reads every
// storage class, and what it costs is in the warning.
TEST_CASE("codegen: CREATE TABLE - an ANY column of a STRICT table") {
    const auto result = generateFull("CREATE TABLE s (id ANY PRIMARY KEY, v ANY) STRICT;");
    REQUIRE(result.code == "struct S {\n"
                           "    std::vector<char> id;\n"
                           "    std::optional<std::vector<char>> v;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"s\",\n"
                           "        make_column(\"id\", &S::id, primary_key()),\n"
                           "        make_column(\"v\", &S::v)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kAnyInStrictWarning("id"), SourceLocation{1, 20}, 3},
                                   {kAnyInStrictWarning("v"), SourceLocation{1, 39}, 3},
                                   {"STRICT is not yet supported in sqlite_orm and was ignored for table s "
                                    "(converted as a regular table)"},
                               });
    REQUIRE(result.errors.empty());
}

// SQLite takes the datatype in every quoting it takes an identifier in — `CREATE TABLE s(a "ANY")
// STRICT` is accepted by sqlite3 3.51, while `ANY(10)` and `COMPANY` are `unknown datatype` — so
// the name is matched whole and unquoted, and the span covers the text as written.
TEST_CASE("codegen: CREATE TABLE - a quoted ANY column of a STRICT table") {
    const auto result = generateFull("CREATE TABLE s (a \"ANY\", b [any], c `Any`) STRICT;");
    REQUIRE(result.code == "struct S {\n"
                           "    std::optional<std::vector<char>> a;\n"
                           "    std::optional<std::vector<char>> b;\n"
                           "    std::optional<std::vector<char>> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"s\",\n"
                           "        make_column(\"a\", &S::a),\n"
                           "        make_column(\"b\", &S::b),\n"
                           "        make_column(\"c\", &S::c)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kAnyInStrictWarning("a"), SourceLocation{1, 19}, 5},
                                   {kAnyInStrictWarning("b"), SourceLocation{1, 28}, 5},
                                   {kAnyInStrictWarning("c"), SourceLocation{1, 37}, 5},
                                   {"STRICT is not yet supported in sqlite_orm and was ignored for table s "
                                    "(converted as a regular table)"},
                               });
    REQUIRE(result.errors.empty());
}

// Outside a STRICT table ANY is a type name SQLite does not know, which is NUMERIC affinity — the
// same the column would have with DECIMAL or DATE on it — so the mapping stays `double` and only
// the report is new. Affinity converts what it can and stores the rest as it is: sqlite3 3.51
// stores `'2.5'` in such a column as the REAL 2.5 and `'x'` as the text 'x', and the text is the
// one a `double` member reads back as 0.
TEST_CASE("codegen: CREATE TABLE - an ANY column outside a STRICT table") {
    const auto result = generateFull("CREATE TABLE t (a ANY, b DECIMAL(10, 2));");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<double> a;\n"
                           "    std::optional<double> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kAnyOutsideStrictWarning("a"), SourceLocation{1, 19}, 3},
                                   {kNumericAffinityWarning("b", "DECIMAL(10, 2)"), SourceLocation{1, 26}, 14},
                               });
    REQUIRE(result.errors.empty());
}

// The affinity rule reads its names as substrings, and this is where the two rules part: `COMPANY`
// holds `any` and is an ordinary NUMERIC-affinity name — sqlite3 3.51 refuses it in a STRICT table
// outright — so neither the mapping nor the report is the one ANY gets: both columns take the
// NUMERIC one.
TEST_CASE("codegen: CREATE TABLE - a type name holding `any` is not ANY") {
    const auto result = generateFull("CREATE TABLE t (a COMPANY, b ANYTHING);");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<double> a;\n"
                           "    std::optional<double> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kNumericAffinityWarning("a", "COMPANY"), SourceLocation{1, 19}, 7},
                                   {kNumericAffinityWarning("b", "ANYTHING"), SourceLocation{1, 30}, 8},
                               });
    REQUIRE(result.errors.empty());
}

// sqlite_orm declares a column by the type_printer of its member, and none prints NUMERIC: a
// column SQLite gives NUMERIC affinity is mapped to `double` and created REAL, which stores `1` as
// `real|1.0` where sqlite3 3.51 stores `integer|1`. The mapping stays — the member reads both
// back as the same value — and the report says what the created schema loses. The rule is the
// last of SQLite's five, so it is every name holding none of the others' substrings.
TEST_CASE("codegen: CREATE TABLE - a column of NUMERIC affinity is reported") {
    const auto result = generateFull("CREATE TABLE t (x NUMERIC, d DATETIME, s STRING);");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<double> x;\n"
                           "    std::optional<double> d;\n"
                           "    std::optional<double> s;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"x\", &T::x),\n"
                           "        make_column(\"d\", &T::d),\n"
                           "        make_column(\"s\", &T::s)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {kNumericAffinityWarning("x", "NUMERIC"), SourceLocation{1, 19}, 7},
                                   {kNumericAffinityWarning("d", "DATETIME"), SourceLocation{1, 30}, 8},
                                   {kNumericAffinityWarning("s", "STRING"), SourceLocation{1, 42}, 6},
                               });
    REQUIRE(result.errors.empty());
}

// The other four affinities are declared by a member type whose type_printer gives the same one
// back, and a BOOLEAN — NUMERIC to SQLite — maps to `bool`, declared INTEGER, an affinity that
// stores exactly what NUMERIC does (the two part only in a CAST). None of them is reported, and
// neither is a column with no type, which is BLOB affinity, nor POINT, which holds `INT` and is
// INTEGER affinity to SQLite, the first rule winning.
TEST_CASE("codegen: CREATE TABLE - no NUMERIC report for the other affinities or BOOLEAN") {
    const auto result =
        generateFull("CREATE TABLE t (a INTEGER, b VARCHAR(5), c BLOB, d DOUBLE PRECISION, e FLOAT, f BOOLEAN, g, "
                     "h POINT);");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "    std::optional<std::vector<char>> c;\n"
                           "    std::optional<double> d;\n"
                           "    std::optional<double> e;\n"
                           "    std::optional<bool> f;\n"
                           "    std::optional<std::vector<char>> g;\n"
                           "    std::optional<int64_t> h;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        make_column(\"c\", &T::c),\n"
                           "        make_column(\"d\", &T::d),\n"
                           "        make_column(\"e\", &T::e),\n"
                           "        make_column(\"f\", &T::f),\n"
                           "        make_column(\"g\", &T::g),\n"
                           "        make_column(\"h\", &T::h)));");
    REQUIRE(result.warnings.empty());
    REQUIRE(result.errors.empty());
}

// A CAST keeps the affinity rule, because there ANY really is one: sqlite3 3.51 answers
// `CAST('x' AS ANY)` with the integer 0, exactly as it answers `CAST('x' AS NUMERIC)`. Only the
// column mapping moved, and the CAST carries the report every NUMERIC cast does.
TEST_CASE("codegen: CAST to ANY stays the NUMERIC cast it is") {
    const auto result = generateFull("SELECT CAST(a AS ANY) FROM t;");
    REQUIRE(result.code == "auto rows = storage.select(as_optional(cast<double>(&T::a)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"CAST to ANY converts by NUMERIC affinity, which keeps a whole number an INTEGER and a "
                 "fractional one a REAL, and sqlite_orm has no cast that writes NUMERIC: it is generated as "
                 "`cast<double>`, which writes CAST(… AS REAL) and turns a whole number into a REAL — over 7, "
                 "`/ 2` answers 3.5 where SQLite answers 3 and `|| 'x'` '7.0x' where it answers '7x', and an "
                 "integer past 2^53 loses precision",
                 SourceLocation{1, 8},
                 14}});
}

TEST_CASE("codegen: STRICT table warning") {
    const auto result = generateFull("CREATE TABLE t (a TEXT) STRICT;");
    REQUIRE_FALSE(result.warnings.empty());
    bool found = false;
    for (const auto& w: result.warnings) {
        if (w.message.find("STRICT") != std::string::npos) {
            found = true;
            break;
        }
    }
    REQUIRE(found);
}

TEST_CASE("codegen: FK DEFERRABLE parsed") {
    auto result = generateFull("CREATE TABLE t (id INT REFERENCES p(id) DEFERRABLE INITIALLY DEFERRED);");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> id;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"id\", &T::id),\n"
                           "        foreign_key(&T::id).references(&P::id)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{"DEFERRABLE INITIALLY DEFERRED on foreign key for column 'id' "
                                        "is not supported in sqlite_orm — ignored in codegen"});
}

// sqlite_orm maps a table by C++26 reflection when the target allows it (upstream #1492): the
// columns and their constraints come off the struct's members and their annotations, so
// `make_table<T>()` takes no column at all. The classical form stays the alternative of the
// `table_mapping_style` decision point, and it is what a target below C++26 gets — the option is
// not even offered there, so nothing about that output changes.
namespace {
    const std::string kTableReflectionComment =
        "The table is mapped by sqlite_orm's reflection-based `make_table<T>()`: the columns and "
        "their constraints are read off the struct's members and `[[= …]]` annotations, and the "
        "`[[= \"…\"_orm_name]]` annotation supplies the table name. This requires a C++26 compiler "
        "with reflection (P2996/P3394); sqlite_orm detects support automatically "
        "(SQLITE_ORM_REFLECTION_SUPPORTED). The `make_table` alternative of the `table_mapping_style` "
        "decision point is the classical form and compiles from C++14 on.";

    const std::string kClassicalOptionDescription =
        "make_table(\"name\", make_column(…)) over a plain struct (wider compiler support)";
    const std::string kReflectionOptionDescription = "C++26 reflection: annotated struct + make_table<T>()";

    /**
     *  The one option a table that has no reflected form is left with, carrying `reason` anchored at
     *  the name of the column that reason is about — `columnLocation`, `columnLength` characters —
     *  since every reason a table's reflected form is blocked for names one column.
     */
    Option classicalOnlyOption(std::string code,
                               const std::string& reason,
                               SourceLocation columnLocation,
                               size_t columnLength) {
        Option option{"make_table", std::move(code), kClassicalOptionDescription};
        option.comments.push_back(
            CodegenComment{"the C++26 reflection alternative is not offered for this table: " + reason,
                           columnLocation,
                           columnLength});
        return option;
    }

    CodeGenResult generateTargetingCpp26(std::string_view sql) {
        CodeGenPolicy policy;
        policy.targetCppStandard = 26;
        return generateWithPolicy(sql, policy);
    }
}  // namespace

TEST_CASE("codegen: CREATE TABLE - targeting C++20 offers no table_mapping_style decision point") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 20;
    const auto result = generateWithPolicy("CREATE TABLE users (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT "
                                           "NULL, score INTEGER DEFAULT 0, handle TEXT COLLATE NOCASE);",
                                           policy);
    REQUIRE(result == CodeGenResult{"struct Users {\n"
                                    "    std::optional<int64_t> id;\n"
                                    "    std::string name;\n"
                                    "    std::optional<int64_t> score;\n"
                                    "    std::optional<std::string> handle;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table(\"users\",\n"
                                    "        make_column(\"id\", &Users::id, primary_key().autoincrement()),\n"
                                    "        make_column(\"name\", &Users::name),\n"
                                    "        make_column(\"score\", &Users::score, default_value(0)),\n"
                                    "        make_column(\"handle\", &Users::handle, collate_nocase())));"});
}

TEST_CASE("codegen: CREATE TABLE - targeting C++26 chooses the reflected mapping") {
    const auto result = generateTargetingCpp26("CREATE TABLE users (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT "
                                               "NOT NULL, score INTEGER DEFAULT 0, handle TEXT COLLATE NOCASE);");
    const std::string classicalCode = "struct Users {\n"
                                      "    std::optional<int64_t> id;\n"
                                      "    std::string name;\n"
                                      "    std::optional<int64_t> score;\n"
                                      "    std::optional<std::string> handle;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"users\",\n"
                                      "        make_column(\"id\", &Users::id, primary_key().autoincrement()),\n"
                                      "        make_column(\"name\", &Users::name),\n"
                                      "        make_column(\"score\", &Users::score, default_value(0)),\n"
                                      "        make_column(\"handle\", &Users::handle, collate_nocase()))";
    const std::string reflectedCode = "struct [[= \"users\"_orm_name]] Users {\n"
                                      "    [[= primary_key().autoincrement()]] std::optional<int64_t> id;\n"
                                      "    std::string name;\n"
                                      "    [[= default_value(0)]] std::optional<int64_t> score;\n"
                                      "    [[= collate_nocase()]] std::optional<std::string> handle;\n"
                                      "};\n"
                                      "\n"
                                      "make_table<Users>()";
    Option reflectedOption{"reflection", reflectedCode, kReflectionOptionDescription};
    reflectedOption.comments.push_back(CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12});
    reflectedOption.minCppStandard = 26;
    REQUIRE(result == CodeGenResult{"struct [[= \"users\"_orm_name]] Users {\n"
                                    "    [[= primary_key().autoincrement()]] std::optional<int64_t> id;\n"
                                    "    std::string name;\n"
                                    "    [[= default_value(0)]] std::optional<int64_t> score;\n"
                                    "    [[= collate_nocase()]] std::optional<std::string> handle;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table<Users>());",
                                    {DecisionPoint{1,
                                                   "table_mapping_style",
                                                   "reflection",
                                                   reflectedCode,
                                                   {Option{"make_table", classicalCode, kClassicalOptionDescription},
                                                    reflectedOption}}},
                                    {},
                                    {},
                                    {CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12}}});
}

// No released compiler implements P2996 yet, so a consumer targeting C++26 has to be able to ask
// for the classical mapping back: the `table_mapping_style` category does exactly that, and both
// variants stay on offer either way.
TEST_CASE("codegen: CREATE TABLE - an explicit make_table policy keeps the classical mapping under C++26") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 26;
    policy.chosenAlternativeValueByCategory["table_mapping_style"] = "make_table";
    const auto result = generateWithPolicy("CREATE TABLE t (a INTEGER PRIMARY KEY);", policy);
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"a\", &T::a, primary_key()))";
    const std::string reflectedCode = "struct [[= \"t\"_orm_name]] T {\n"
                                      "    [[= primary_key()]] std::optional<int64_t> a;\n"
                                      "};\n"
                                      "\n"
                                      "make_table<T>()";
    Option reflectedOption{"reflection", reflectedCode, kReflectionOptionDescription};
    reflectedOption.comments.push_back(CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12});
    reflectedOption.minCppStandard = 26;
    REQUIRE(result == CodeGenResult{"struct T {\n"
                                    "    std::optional<int64_t> a;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table(\"t\",\n"
                                    "        make_column(\"a\", &T::a, primary_key())));",
                                    {DecisionPoint{1,
                                                   "table_mapping_style",
                                                   "make_table",
                                                   classicalCode,
                                                   {Option{"make_table", classicalCode, kClassicalOptionDescription},
                                                    reflectedOption}}}});
}

// The other way round the standard wins: below C++26 the reflected form does not compile, so
// asking for it changes nothing — there is no decision point to answer in the first place.
TEST_CASE("codegen: CREATE TABLE - an explicit reflection policy is overridden by targetCppStandard 20") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 20;
    policy.chosenAlternativeValueByCategory["table_mapping_style"] = "reflection";
    const auto result = generateWithPolicy("CREATE TABLE t (a INTEGER PRIMARY KEY);", policy);
    REQUIRE(result == CodeGenResult{"struct T {\n"
                                    "    std::optional<int64_t> a;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table(\"t\",\n"
                                    "        make_column(\"a\", &T::a, primary_key())));"});
}

// A table that has no reflected form has nothing to switch to either: the policy is answered by
// the one option there is.
TEST_CASE("codegen: CREATE TABLE - an explicit reflection policy cannot revive a blocked table") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 26;
    policy.chosenAlternativeValueByCategory["table_mapping_style"] = "reflection";
    const auto result = generateWithPolicy("CREATE TABLE t (a INTEGER, b INTEGER AS (a + 1));", policy);
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "    std::optional<int64_t> b;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"a\", &T::a),\n"
                                      "        make_column(\"b\", &T::b, as(c(&T::a) + 1)))";
    REQUIRE(result.decisionPoints ==
            std::vector<DecisionPoint>{
                DecisionPoint{3,
                              "table_mapping_style",
                              "make_table",
                              classicalCode,
                              {classicalOnlyOption(classicalCode,
                                                   "generated column `b` names members of the struct being declared, "
                                                   "which an annotation cannot",
                                                   SourceLocation{1, 28},
                                                   1)}}});
}

// A table-level constraint is no annotation: it stays a call argument, of `make_table<T>(…)` this
// time, and `.without_rowid()` still follows the call.
TEST_CASE("codegen: CREATE TABLE - table-level constraints stay arguments of the reflected make_table") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER, b INTEGER, PRIMARY KEY(a, b)) WITHOUT "
                                               "ROWID;");
    REQUIRE(result.code == "struct [[= \"t\"_orm_name]] T {\n"
                           "    int64_t a = 0;\n"
                           "    int64_t b = 0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<T>(\n"
                           "        primary_key(&T::a, &T::b)).without_rowid());");
    REQUIRE(result.decisionPoints.size() == 1);
    REQUIRE(result.decisionPoints.at(0).chosenValue == "reflection");
    REQUIRE(result.decisionPoints.at(0).options.at(0).code == "struct T {\n"
                                                              "    int64_t a = 0;\n"
                                                              "    int64_t b = 0;\n"
                                                              "};\n"
                                                              "\n"
                                                              "make_table(\"t\",\n"
                                                              "        make_column(\"a\", &T::a),\n"
                                                              "        make_column(\"b\", &T::b),\n"
                                                              "        primary_key(&T::a, &T::b)).without_rowid()");
}

TEST_CASE("codegen: CREATE TABLE - a foreign key stays an argument of the reflected make_table") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (id INT REFERENCES p(id) ON DELETE CASCADE, u TEXT);");
    REQUIRE(result.code == "struct [[= \"t\"_orm_name]] T {\n"
                           "    std::optional<int64_t> id;\n"
                           "    std::optional<std::string> u;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<T>(\n"
                           "        foreign_key(&T::id).references(&P::id).on_delete.cascade()));");
}

TEST_CASE("codegen: CREATE TABLE - a table CHECK stays an argument of the reflected make_table") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER, CHECK(a > 0));");
    REQUIRE(result.code == "struct [[= \"t\"_orm_name]] T {\n"
                           "    std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<T>(\n"
                           "        check(c(&T::a) > 0)));");
}

// A reflected column is named after the member it reflects — sqlite_orm reads
// `std::meta::identifier_of`, and there is no renaming — so a column name C++ cannot spell leaves
// the table on the classical mapping even under C++26, with the reason on the one option offered.
TEST_CASE("codegen: CREATE TABLE - a column name that is no C++ identifier keeps the classical mapping") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (\"first name\" TEXT, id INTEGER PRIMARY KEY);");
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<std::string> first_name;\n"
                                      "    std::optional<int64_t> id;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"first name\", &T::first_name),\n"
                                      "        make_column(\"id\", &T::id, primary_key()))";
    REQUIRE(result == CodeGenResult{"struct T {\n"
                                    "    std::optional<std::string> first_name;\n"
                                    "    std::optional<int64_t> id;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table(\"t\",\n"
                                    "        make_column(\"first name\", &T::first_name),\n"
                                    "        make_column(\"id\", &T::id, primary_key())));",
                                    {DecisionPoint{1,
                                                   "table_mapping_style",
                                                   "make_table",
                                                   classicalCode,
                                                   {classicalOnlyOption(classicalCode,
                                                                        "column `first name` is not a C++ identifier, "
                                                                        "and a reflected column is named after the "
                                                                        "member it reflects",
                                                                        SourceLocation{1, 17},
                                                                        12)}}},
                                    {CodegenWarning{"table t: column `first name` is not a C++ identifier; the member "
                                                    "holding it is named `first_name`",
                                                    SourceLocation{1, 17},
                                                    12}}});
}

// An annotation is a constant expression, and a text DEFAULT is generated as a pointer to a string
// literal, which is not one.
TEST_CASE("codegen: CREATE TABLE - a text DEFAULT keeps the classical mapping under C++26") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER, b TEXT DEFAULT 'x');");
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "    std::optional<std::string> b;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"a\", &T::a),\n"
                                      "        make_column(\"b\", &T::b, default_value(\"x\")))";
    REQUIRE(result.decisionPoints ==
            std::vector<DecisionPoint>{
                DecisionPoint{1,
                              "table_mapping_style",
                              "make_table",
                              classicalCode,
                              {classicalOnlyOption(classicalCode,
                                                   "the DEFAULT of column `b` is generated as `\"x\"`, which is not a "
                                                   "constant expression an annotation can carry",
                                                   SourceLocation{1, 28},
                                                   1)}}});
}

// `default_value(nullptr)` is a `default_t<std::nullptr_t>`, a structural type, so DEFAULT NULL is a
// constant expression an annotation carries like a number.
TEST_CASE("codegen: CREATE TABLE - a DEFAULT NULL annotates the member of the reflected struct") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER DEFAULT NULL);");
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"a\", &T::a, default_value(nullptr)))";
    const std::string reflectedCode = "struct [[= \"t\"_orm_name]] T {\n"
                                      "    [[= default_value(nullptr)]] std::optional<int64_t> a;\n"
                                      "};\n"
                                      "\n"
                                      "make_table<T>()";
    Option reflectedOption{"reflection", reflectedCode, kReflectionOptionDescription};
    reflectedOption.comments.push_back(CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12});
    reflectedOption.minCppStandard = 26;
    REQUIRE(result == CodeGenResult{"struct [[= \"t\"_orm_name]] T {\n"
                                    "    [[= default_value(nullptr)]] std::optional<int64_t> a;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table<T>());",
                                    {DecisionPoint{1,
                                                   "table_mapping_style",
                                                   "reflection",
                                                   reflectedCode,
                                                   {Option{"make_table", classicalCode, kClassicalOptionDescription},
                                                    reflectedOption}}},
                                    {},
                                    {},
                                    {CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12}}});
}

// `current_timestamp()`, `current_date()` and `current_time()` return empty structs, but sqlite_orm
// declares them `inline` without `constexpr`, so the call is no constant expression and the table
// keeps the classical mapping — whether the keyword is written bare or in parentheses.
TEST_CASE("codegen: CREATE TABLE - a DEFAULT CURRENT_TIMESTAMP keeps the classical mapping under C++26") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER, created TEXT DEFAULT CURRENT_TIMESTAMP);");
    const std::string classicalCode =
        "struct T {\n"
        "    std::optional<int64_t> a;\n"
        "    std::optional<std::string> created;\n"
        "};\n"
        "\n"
        "make_table(\"t\",\n"
        "        make_column(\"a\", &T::a),\n"
        "        make_column(\"created\", &T::created, default_value(current_timestamp())))";
    REQUIRE(result.decisionPoints ==
            std::vector<DecisionPoint>{
                DecisionPoint{1,
                              "table_mapping_style",
                              "make_table",
                              classicalCode,
                              {classicalOnlyOption(classicalCode,
                                                   "the DEFAULT of column `created` is generated as "
                                                   "`current_timestamp()`, which sqlite_orm does not declare "
                                                   "constexpr, so an annotation cannot carry it",
                                                   SourceLocation{1, 28},
                                                   7)}}});
}

TEST_CASE("codegen: CREATE TABLE - a parenthesized DEFAULT (CURRENT_DATE) keeps the classical mapping under C++26") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (d TEXT DEFAULT (CURRENT_DATE));");
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<std::string> d;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"d\", &T::d, default_value(current_date())))";
    REQUIRE(result.decisionPoints ==
            std::vector<DecisionPoint>{
                DecisionPoint{1,
                              "table_mapping_style",
                              "make_table",
                              classicalCode,
                              {classicalOnlyOption(classicalCode,
                                                   "the DEFAULT of column `d` is generated as `current_date()`, which "
                                                   "sqlite_orm does not declare constexpr, so an annotation cannot "
                                                   "carry it",
                                                   SourceLocation{1, 17},
                                                   1)}}});
}

// `unique_t` is one of sqlite_orm's column constraints (`is_column_constraint`), and a member
// annotation is handed straight to `make_column()`, whose only gate is that very list — so a
// column UNIQUE annotates the member like the primary key and the collation do.
TEST_CASE("codegen: CREATE TABLE - a column UNIQUE annotates the member of the reflected struct") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER UNIQUE);");
    REQUIRE(result.code == "struct [[= \"t\"_orm_name]] T {\n"
                           "    [[= unique()]] std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<T>());");
    REQUIRE(result.decisionPoints.size() == 1);
    REQUIRE(result.decisionPoints.at(0).chosenValue == "reflection");
    REQUIRE(result.decisionPoints.at(0).options.at(0).code == "struct T {\n"
                                                              "    std::optional<int64_t> a;\n"
                                                              "};\n"
                                                              "\n"
                                                              "make_table(\"t\",\n"
                                                              "        make_column(\"a\", &T::a, unique()))");
}

// A column CHECK names the struct's own members, which a member annotation cannot, but SQLite
// checks it exactly as it checks a table CHECK and `check_t` is one of sqlite_orm's table
// constraints — so the reflected form passes it to `make_table<T>(…)` and the classical one keeps
// it in `make_column()`.
TEST_CASE("codegen: CREATE TABLE - a column CHECK becomes a check() argument of the reflected make_table") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER CHECK(a > 0));");
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"a\", &T::a, check(c(&T::a) > 0)))";
    const std::string reflectedCode = "struct [[= \"t\"_orm_name]] T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "};\n"
                                      "\n"
                                      "make_table<T>(\n"
                                      "        check(c(&T::a) > 0))";
    Option reflectedOption{"reflection", reflectedCode, kReflectionOptionDescription};
    reflectedOption.comments.push_back(CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12});
    reflectedOption.minCppStandard = 26;
    REQUIRE(result == CodeGenResult{"struct [[= \"t\"_orm_name]] T {\n"
                                    "    std::optional<int64_t> a;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table<T>(\n"
                                    "        check(c(&T::a) > 0)));",
                                    {DecisionPoint{3,
                                                   "table_mapping_style",
                                                   "reflection",
                                                   reflectedCode,
                                                   {Option{"make_table", classicalCode, kClassicalOptionDescription},
                                                    reflectedOption}}},
                                    {},
                                    {},
                                    {CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12}}});
}

// Every CHECK of a column moves to `make_table<T>(…)`, in source order, not only the last one.
TEST_CASE(
    "codegen: CREATE TABLE - several CHECKs on one column all become check() arguments of the reflected make_table") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER CHECK(a > 0) CHECK(a < 10), CHECK(a <> 5));");
    REQUIRE(result.code == "struct [[= \"t\"_orm_name]] T {\n"
                           "    std::optional<int64_t> a;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<T>(\n"
                           "        check(c(&T::a) > 0),\n"
                           "        check(c(&T::a) < 10),\n"
                           "        check(c(&T::a) != 5)));");
    REQUIRE(result.decisionPoints.size() == 1);
    REQUIRE(result.decisionPoints.at(0).chosenValue == "reflection");
    REQUIRE(result.decisionPoints.at(0).options.at(0).code ==
            "struct T {\n"
            "    std::optional<int64_t> a;\n"
            "};\n"
            "\n"
            "make_table(\"t\",\n"
            "        make_column(\"a\", &T::a, check(c(&T::a) > 0), check(c(&T::a) < 10)),\n"
            "        check(c(&T::a) != 5))");
}

// The column CHECKs come first, in column order, the way SQLite reads them before the table's own
// constraints; those follow in the order the classical form spells them, and `.without_rowid()`
// still closes the call. Neither form loses or gains a constraint.
TEST_CASE("codegen: CREATE TABLE - column CHECKs precede the table constraints of the reflected make_table") {
    const auto result = generateTargetingCpp26(
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER CHECK(a > 0) UNIQUE, b TEXT, c INTEGER CHECK(c < a) "
        "REFERENCES t(id), CHECK(a < b), UNIQUE(a, b)) WITHOUT ROWID;");
    REQUIRE(result.code == "struct [[= \"t\"_orm_name]] T {\n"
                           "    [[= primary_key()]] int64_t id = 0;\n"
                           "    [[= unique()]] std::optional<int64_t> a;\n"
                           "    std::optional<std::string> b;\n"
                           "    std::optional<int64_t> c;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<T>(\n"
                           "        check(c(&T::a) > 0),\n"
                           "        check(c(&T::c) < &T::a),\n"
                           "        foreign_key(&T::c).references(&T::id),\n"
                           "        sqlite_orm::unique(&T::a, &T::b),\n"
                           "        check(c(&T::a) < &T::b)).without_rowid());");
    REQUIRE(result.decisionPoints.size() == 1);
    REQUIRE(result.decisionPoints.at(0).chosenValue == "reflection");
    REQUIRE(result.decisionPoints.at(0).options.at(0).code ==
            "struct T {\n"
            "    int64_t id = 0;\n"
            "    std::optional<int64_t> a;\n"
            "    std::optional<std::string> b;\n"
            "    std::optional<int64_t> c;\n"
            "};\n"
            "\n"
            "make_table(\"t\",\n"
            "        make_column(\"id\", &T::id, primary_key()),\n"
            "        make_column(\"a\", &T::a, unique(), check(c(&T::a) > 0)),\n"
            "        make_column(\"b\", &T::b),\n"
            "        make_column(\"c\", &T::c, check(c(&T::c) < &T::a)),\n"
            "        foreign_key(&T::c).references(&T::id),\n"
            "        sqlite_orm::unique(&T::a, &T::b),\n"
            "        check(c(&T::a) < &T::b)).without_rowid()");
}

// Asked for the classical mapping, a C++26 target gets the column CHECK where it always was.
TEST_CASE("codegen: CREATE TABLE - an explicit make_table policy keeps a column CHECK inside make_column") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 26;
    policy.chosenAlternativeValueByCategory["table_mapping_style"] = "make_table";
    const auto result = generateWithPolicy("CREATE TABLE t (a INTEGER CHECK(a > 0), b INTEGER, CHECK(b > a));", policy);
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a;\n"
                           "    std::optional<int64_t> b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a\", &T::a, check(c(&T::a) > 0)),\n"
                           "        make_column(\"b\", &T::b),\n"
                           "        check(c(&T::b) > &T::a)));");
    REQUIRE(result.decisionPoints.size() == 1);
    REQUIRE(result.decisionPoints.at(0).chosenValue == "make_table");
    REQUIRE(result.decisionPoints.at(0).options.at(1).code == "struct [[= \"t\"_orm_name]] T {\n"
                                                              "    std::optional<int64_t> a;\n"
                                                              "    std::optional<int64_t> b;\n"
                                                              "};\n"
                                                              "\n"
                                                              "make_table<T>(\n"
                                                              "        check(c(&T::a) > 0),\n"
                                                              "        check(c(&T::b) > &T::a))");
}

// Below C++26 there is no reflected form to move the CHECK to: the output is the classical one.
TEST_CASE("codegen: CREATE TABLE - a column CHECK stays inside make_column below C++26") {
    CodeGenPolicy policy;
    policy.targetCppStandard = 20;
    const auto result = generateWithPolicy("CREATE TABLE t (a INTEGER CHECK(a > 0));", policy);
    REQUIRE(result == CodeGenResult{"struct T {\n"
                                    "    std::optional<int64_t> a;\n"
                                    "};\n"
                                    "\n"
                                    "auto storage = make_storage(\"\",\n"
                                    "    make_table(\"t\",\n"
                                    "        make_column(\"a\", &T::a, check(c(&T::a) > 0))));"});
}

// A generated column names the struct's own members too, but it belongs to the column: sqlite_orm
// has no table constraint to pass it to `make_table<T>(…)` as.
TEST_CASE("codegen: CREATE TABLE - a generated column keeps the classical mapping under C++26") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER, b INTEGER AS (a + 1));");
    const std::string classicalCode = "struct T {\n"
                                      "    std::optional<int64_t> a;\n"
                                      "    std::optional<int64_t> b;\n"
                                      "};\n"
                                      "\n"
                                      "make_table(\"t\",\n"
                                      "        make_column(\"a\", &T::a),\n"
                                      "        make_column(\"b\", &T::b, as(c(&T::a) + 1)))";
    REQUIRE(result.decisionPoints ==
            std::vector<DecisionPoint>{
                DecisionPoint{3,
                              "table_mapping_style",
                              "make_table",
                              classicalCode,
                              {classicalOnlyOption(classicalCode,
                                                   "generated column `b` names members of the struct being declared, "
                                                   "which an annotation cannot",
                                                   SourceLocation{1, 28},
                                                   1)}}});
}

// Both hints a table's mapping produces are underlined by the consumers that read them, so each
// has to point at what it names: the reason a reflected form is blocked is about one column of the
// table, and the hint that the reflected form was taken is about the statement, which is its
// opening keywords — the span a warning about the statement as a whole already uses.
TEST_CASE("codegen: CREATE TABLE - a mapping hint is anchored at what it names") {
    // The blocked-reflection hint names a column, and the column is where it points: written
    // across lines, the table leaves `age` on the third one, far from the CREATE the statement
    // starts with.
    const auto blocked = generateTargetingCpp26("CREATE TABLE users (\n"
                                                "  id INTEGER PRIMARY KEY,\n"
                                                "  age INTEGER AS (id + 1),\n"
                                                "  name TEXT\n"
                                                ");");
    REQUIRE(blocked.decisionPoints.at(0).options.at(0).comments ==
            std::vector<CodegenComment>{
                CodegenComment{"the C++26 reflection alternative is not offered for this table: generated column "
                               "`age` names members of the struct being declared, which an annotation cannot",
                               SourceLocation{3, 3},
                               3}});
    // The hint that the reflected form was taken is about the whole table, and what it underlines
    // is the keywords that open the statement: the same table written on one line and across three
    // is underlined the same way, where underlining the statement itself would cover as much of it
    // as happens to fit on the first line.
    const std::vector<CodegenComment> createTableHint{
        CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 12}};
    REQUIRE(generateTargetingCpp26("CREATE TABLE t (a INTEGER);").comments == createTableHint);
    REQUIRE(generateTargetingCpp26("CREATE TABLE t (\n  a INTEGER\n);").comments == createTableHint);
    // Those keywords are not always the 12 characters of `CREATE TABLE` — TEMP names three of them
    // — and SQLite takes a newline between them, which ends the span as it ends every span drawn
    // inside one line.
    REQUIRE(generateTargetingCpp26("CREATE TEMP TABLE t (a INTEGER);").comments ==
            std::vector<CodegenComment>{CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 17}});
    REQUIRE(generateTargetingCpp26("CREATE\nTABLE t (a INTEGER);").comments ==
            std::vector<CodegenComment>{CodegenComment{kTableReflectionComment, SourceLocation{1, 1}, 6}});
    // A table no parse built has no keywords to point at, and the hint about it goes out plain.
    CodeGenPolicy policy;
    policy.targetCppStandard = 26;
    CodeGenerator codeGenerator;
    codeGenerator.codeGenPolicy = &policy;
    const CreateTableNode table{"t", {ColumnDef{"a", "INTEGER"}}, false, SourceLocation{1, 1}};
    REQUIRE(codeGenerator.createTableParts(table).comments == std::vector<CodegenComment>{kTableReflectionComment});
}

// What a consumer reading `--json` gets: the decision point carries both variants, each with the
// C++ standard it needs, so a playground can offer the classical mapping to a user whose compiler
// has no reflection.
TEST_CASE("codegen: CREATE TABLE - the table_mapping_style decision point reaches --json") {
    const auto result = generateTargetingCpp26("CREATE TABLE t (a INTEGER);");
    REQUIRE(
        decisionPointsToJson(result.decisionPoints) ==
        R"JSON([{"category":"table_mapping_style","chosenCode":"struct [[= \"t\"_orm_name]] T {\n    std::optional<int64_t> a;\n};\n\nmake_table<T>()","chosenValue":"reflection","id":1,"options":[{"code":"struct T {\n    std::optional<int64_t> a;\n};\n\nmake_table(\"t\",\n        make_column(\"a\", &T::a))","comments":[],"description":"make_table(\"name\", make_column(…)) over a plain struct (wider compiler support)","hidden":false,"minCppStandard":14,"value":"make_table"},{"code":"struct [[= \"t\"_orm_name]] T {\n    std::optional<int64_t> a;\n};\n\nmake_table<T>()","comments":["The table is mapped by sqlite_orm's reflection-based `make_table<T>()`: the columns and their constraints are read off the struct's members and `[[= …]]` annotations, and the `[[= \"…\"_orm_name]]` annotation supplies the table name. This requires a C++26 compiler with reflection (P2996/P3394); sqlite_orm detects support automatically (SQLITE_ORM_REFLECTION_SUPPORTED). The `make_table` alternative of the `table_mapping_style` decision point is the classical form and compiles from C++14 on."],"description":"C++26 reflection: annotated struct + make_table<T>()","hidden":false,"minCppStandard":26,"value":"reflection"}]}])JSON");
}

// An SQL name reaches the struct as a C++ identifier, and it is rewritten character by character:
// `üü` and `ää` are two characters each — not the four bytes each takes — so they stay two
// distinct members instead of collapsing into the same run of underscores, which is a struct that
// declares one member twice and does not compile. SQLite takes non-ASCII in a bare identifier as
// readily as in a quoted one, so this is not an exotic schema.
TEST_CASE("codegen: CREATE TABLE - non-ASCII column names become members of their own") {
    const auto result = generateFull("CREATE TABLE t (üü INTEGER, ää INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> u00FCu00FC;\n"
                           "    std::optional<int64_t> u00E4u00E4;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"üü\", &T::u00FCu00FC),\n"
                           "        make_column(\"ää\", &T::u00E4u00E4)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"table t: column `üü` is not a C++ identifier; the member holding it is named `u00FCu00FC`",
                 SourceLocation{1, 17},
                 2},
                {"table t: column `ää` is not a C++ identifier; the member holding it is named `u00E4u00E4`",
                 SourceLocation{1, 29},
                 2}});
}

// A character above the basic multilingual plane is written the way C++ writes one, with the eight
// hex digits of its code point; a byte that is no character at all — SQLite takes those in an
// identifier too — is written as that byte, `x` and its two hex digits in the member's name and
// its octal escape in the column's string literal.
TEST_CASE("codegen: CREATE TABLE - a column name outside the basic multilingual plane") {
    const auto result = generateFull("CREATE TABLE t (🙂 INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> U0001F642;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"🙂\", &T::U0001F642)));");
}

TEST_CASE("codegen: CREATE TABLE - a column name that is not valid UTF-8 at all") {
    const std::string sql = "CREATE TABLE t (" + std::string(2, static_cast<char>(0x80)) + " INTEGER)";
    const auto result = generateFull(sql);
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> x80x80;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"\\200\\200\", &T::x80x80)));");
}

// Each of these is a lead byte followed by what could pass for its continuation, and none of them is
// a character: `C0 AF` and `E0 80 80` are overlong spellings of `/` and of U+0000, `ED A0 80` is
// the surrogate half U+D800, `F5 80 80 80` would be U+140000, past the last code point, and
// `F0 9F 99` stops one byte short of `🙂`. `F0 8F BF BF` is an overlong U+FFFF and `F4 90 80 80`
// would be U+110000, and in `E2 82 41` and `E2 82 C0` the third byte is no continuation, so the `A`
// after `E2 82` stays a letter of its own. SQLite takes every one of them as a column name, so
// each is spelled byte by byte — and all of its bytes, so that two names differing only after the
// lead byte do not end up as one member.
TEST_CASE("codegen: CREATE TABLE - column names that only look like UTF-8 are spelled byte by byte") {
    const std::string sql = "CREATE TABLE t (\xC0\xAF INTEGER, \xE0\x80\x80 INTEGER, \xED\xA0\x80 INTEGER, "
                            "\xF5\x80\x80\x80 INTEGER, \xF0\x9F\x99 INTEGER, \xF0\x8F\xBF\xBF INTEGER, "
                            "\xF4\x90\x80\x80 INTEGER, \xE2\x82"
                            "A INTEGER, \xE2\x82\xC0 INTEGER)";
    const auto result = generateFull(sql);
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> xC0xAF;\n"
                           "    std::optional<int64_t> xE0x80x80;\n"
                           "    std::optional<int64_t> xEDxA0x80;\n"
                           "    std::optional<int64_t> xF5x80x80x80;\n"
                           "    std::optional<int64_t> xF0x9Fx99;\n"
                           "    std::optional<int64_t> xF0x8FxBFxBF;\n"
                           "    std::optional<int64_t> xF4x90x80x80;\n"
                           "    std::optional<int64_t> xE2x82A;\n"
                           "    std::optional<int64_t> xE2x82xC0;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"\\300\\257\", &T::xC0xAF),\n"
                           "        make_column(\"\\340\\200\\200\", &T::xE0x80x80),\n"
                           "        make_column(\"\\355\\240\\200\", &T::xEDxA0x80),\n"
                           "        make_column(\"\\365\\200\\200\\200\", &T::xF5x80x80x80),\n"
                           "        make_column(\"\\360\\237\\231\", &T::xF0x9Fx99),\n"
                           "        make_column(\"\\360\\217\\277\\277\", &T::xF0x8FxBFxBF),\n"
                           "        make_column(\"\\364\\220\\200\\200\", &T::xF4x90x80x80),\n"
                           "        make_column(\"\\342\\202A\", &T::xE2x82A),\n"
                           "        make_column(\"\\342\\202\\300\", &T::xE2x82xC0)));");
}

// SQLite takes a quoted name that starts with a digit, and C++ takes no identifier that does, so
// the member is led by a `_`.
TEST_CASE("codegen: CREATE TABLE - a column name that starts with a digit") {
    const auto result = generateFull("CREATE TABLE t (\"1t\" INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> _1t;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"1t\", &T::_1t)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"table t: column `1t` is not a C++ identifier; the member holding it is named `_1t`",
                 SourceLocation{1, 17},
                 4}});
}

// Two names C++ has one spelling for is a member declared twice, which no amount of rewriting can
// avoid — it happens to plain ASCII names as readily as to any other — so it is reported, anchored
// at the name that lands on the member second, quotes and all.
TEST_CASE("codegen: CREATE TABLE - two column names mapped to one member are reported") {
    const auto result = generateFull("CREATE TABLE t (\"a-b\" INTEGER, \"a b\" INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> a_b;\n"
                           "    std::optional<int64_t> a_b;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"a-b\", &T::a_b),\n"
                           "        make_column(\"a b\", &T::a_b)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"table t: column `a-b` is not a C++ identifier; the member holding it is named `a_b`",
                 SourceLocation{1, 17},
                 5},
                {"table t: columns `a-b` and `a b` are both named `a_b` in C++; the generated struct declares that "
                 "member twice and does not compile",
                 SourceLocation{1, 32},
                 5}});
}

// `char`, `class` and `int` are ordinary column names — SQLite takes all three bare — and not one
// of them can name a member, so each member takes a trailing `_`, the way sqlite_orm names its own
// `char_` and `typeof_`. The column keeps its name: `make_column` is handed it, so the SQL the
// storage writes and reads says `class`, not `class_`.
TEST_CASE("codegen: CREATE TABLE - a column named with a C++ keyword") {
    const auto result = generateFull("CREATE TABLE k (char INTEGER, class TEXT, int REAL)");
    REQUIRE(result.code == "struct K {\n"
                           "    std::optional<int64_t> char_;\n"
                           "    std::optional<std::string> class_;\n"
                           "    std::optional<double> int_;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"k\",\n"
                           "        make_column(\"char\", &K::char_),\n"
                           "        make_column(\"class\", &K::class_),\n"
                           "        make_column(\"int\", &K::int_)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {"table k: column `char` is a C++ keyword; the member holding it is named `char_`",
                                    SourceLocation{1, 17},
                                    4},
                                   {"table k: column `class` is a C++ keyword; the member holding it is named `class_`",
                                    SourceLocation{1, 31},
                                    5},
                                   {"table k: column `int` is a C++ keyword; the member holding it is named `int_`",
                                    SourceLocation{1, 43},
                                    3}});
}

// A keyword quoted in SQL is the same keyword once the quotes are gone, and the warning names the
// column as it was written.
TEST_CASE("codegen: CREATE TABLE - a quoted column named with a C++ keyword") {
    const auto result = generateFull("CREATE TABLE k (\"delete\" INTEGER, [new] INTEGER, Class TEXT)");
    REQUIRE(result.code == "struct K {\n"
                           "    std::optional<int64_t> delete_;\n"
                           "    std::optional<int64_t> new_;\n"
                           "    std::optional<std::string> Class;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"k\",\n"
                           "        make_column(\"delete\", &K::delete_),\n"
                           "        make_column(\"new\", &K::new_),\n"
                           "        make_column(\"Class\", &K::Class)));");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"table k: column `delete` is a C++ keyword; the member holding it is named `delete_`",
                 SourceLocation{1, 17},
                 8},
                {"table k: column `new` is a C++ keyword; the member holding it is named `new_`",
                 SourceLocation{1, 35},
                 5}});
}

// The trailing `_` can meet a column that is already spelled with it, which is the same member
// declared twice as any other two names C++ spells alike, and is reported the same way.
TEST_CASE("codegen: CREATE TABLE - a keyword column next to its own member name is reported") {
    const auto result = generateFull("CREATE TABLE k (class TEXT, class_ TEXT)");
    REQUIRE(result.warnings ==
            std::vector<CodegenWarning>{
                {"table k: column `class` is a C++ keyword; the member holding it is named `class_`",
                 SourceLocation{1, 17},
                 5},
                {"table k: columns `class` and `class_` are both named `class_` in C++; the generated struct "
                 "declares that member twice and does not compile",
                 SourceLocation{1, 29},
                 6}});
}

// A statement over such a table names the member the table's struct declares.
TEST_CASE("codegen: SELECT - a column named with a C++ keyword is read through its member") {
    const auto result = generateLastOfBatch("CREATE TABLE k (class TEXT, int INTEGER); "
                                            "SELECT class FROM k WHERE int > 1");
    REQUIRE(result.code == "auto rows = storage.select(&K::class_, where(c(&K::int_) > 1));");
}

// SQLite takes a name of no characters at all: `""` is a column called nothing, and it reads and
// writes like any other. C++ has no identifier of no characters, so the member is named with the
// one character that carries no letters — without it the struct declared a member with no name at
// all, which no compiler takes.
TEST_CASE("codegen: CREATE TABLE - an empty column name still names a member") {
    const auto result = generateFull("CREATE TABLE t (\"\" INTEGER)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<int64_t> _;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\",\n"
                           "        make_column(\"\", &T::_)));");
    REQUIRE(result.warnings == std::vector<CodegenWarning>{
                                   {"table t: column `` is not a C++ identifier; the member holding it is named `_`",
                                    SourceLocation{1, 17},
                                    2}});
}

// SQLite takes a backslash, a double quote and a line break inside a quoted name, and stores the
// name as written — sqlite3 3.51.0 creates `"a\b"` and `"new<LF>line"` without a word. The name
// reaches C++ as a string literal, where the same characters are escapes: written through as they
// were, `"a\b"` names a table `a<BS>b` that is not in the database, `"c\\d"` a column with one
// backslash in place of two, and a line break ends the literal before its closing quote.
TEST_CASE("codegen: CREATE TABLE - a name holding a backslash or a quote or a line break is escaped") {
    const auto result = generateFull("CREATE TABLE \"a\\b\" (\"c\\\\d\" TEXT, [q\"t] INTEGER, \"new\nline\" TEXT)");
    REQUIRE(result.code == "struct AB {\n"
                           "    std::optional<std::string> c__d;\n"
                           "    std::optional<int64_t> q_t;\n"
                           "    std::optional<std::string> new_line;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"a\\\\b\",\n"
                           "        make_column(\"c\\\\\\\\d\", &AB::c__d),\n"
                           "        make_column(\"q\\\"t\", &AB::q_t),\n"
                           "        make_column(\"new\\nline\", &AB::new_line)));");
}

// A control character with no escape of its own, and a byte that is no UTF-8 character at all —
// SQLite takes both in a name — go in as a three-digit octal escape, which stops after its third
// digit and so leaves the `9` that follows a character of its own. A character that is well-formed
// UTF-8 is written through as it is.
TEST_CASE("codegen: CREATE TABLE - a control character or a stray byte in a name is an octal escape") {
    const auto result = generateFull("CREATE TABLE \"t\x01\" (\"\xc3\xa9\xff"
                                     "9\" TEXT)");
    REQUIRE(result.code == "struct T {\n"
                           "    std::optional<std::string> u00E9xFF9;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table(\"t\\001\",\n"
                           "        make_column(\"\xc3\xa9\\377"
                           "9\", &T::u00E9xFF9)));");
}

// The C++26 form names the table in the struct's annotation rather than in `make_table`, and the
// annotation is a string literal as well. The name is written as it is once its SQL quotes are
// gone: the single quotes inside `"'a\b'"` are part of it (sqlite3 3.51.0 stores `'a\b'`), and
// the annotation used to strip them a second time and name a table `a\b` instead.
TEST_CASE("codegen: CREATE TABLE - the reflected table's annotation escapes its name") {
    const auto result = generateTargetingCpp26("CREATE TABLE \"'a\\b'\" (x INTEGER)");
    REQUIRE(result.code == "struct [[= \"'a\\\\b'\"_orm_name]] AB {\n"
                           "    std::optional<int64_t> x;\n"
                           "};\n"
                           "\n"
                           "auto storage = make_storage(\"\",\n"
                           "    make_table<AB>());");
}
