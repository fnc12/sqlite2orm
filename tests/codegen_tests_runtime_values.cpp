#include "codegen_tests_common.hpp"
#include "temp_build_dir.hpp"

#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    /**
     *  The source of a program around the generated select statements, each printing the value of
     *  its first row — `NULL` for a row the result type can hold a NULL in and does. The single
     *  row of `users` holds `a = rowValue`, and `a` is declared `fieldType`.
     */
    std::string selectsProgramSource(const std::vector<std::string>& selectStatements,
                                     std::string_view fieldType,
                                     std::string_view rowValue) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <cstdio>\n"
                   "#include <iostream>\n"
                   "#include <limits>\n"
                   "#include <memory>\n"
                   "#include <optional>\n"
                   "#include <vector>\n"
                   "\n"
                   "struct User {\n"
                   "    "
                << fieldType
                << " a{};\n"
                   "};\n"
                   "\n"
                   "void printValue(std::nullptr_t) {\n"
                   "    std::cout << \"NULL\" << '\\n';\n"
                   "}\n"
                   "\n"
                   // A BLOB is printed the way SQLite writes one, so that every byte of it is
                   // compared: a value read back through a `std::string` is cut at the first NUL
                   // byte and still prints as a plausible text.
                   "void printValue(const std::vector<char>& value) {\n"
                   "    std::cout << \"x'\";\n"
                   "    for(unsigned char byte: value) {\n"
                   "        char digits[3];\n"
                   "        std::snprintf(digits, sizeof(digits), \"%02X\", byte);\n"
                   "        std::cout << digits;\n"
                   "    }\n"
                   "    std::cout << \"'\" << '\\n';\n"
                   "}\n"
                   "\n"
                   "template<class T>\n"
                   "void printValue(const T& value) {\n"
                   "    std::cout << value << '\\n';\n"
                   "}\n"
                   "\n"
                   "template<class T>\n"
                   "void printValue(const std::optional<T>& value) {\n"
                   "    value ? printValue(*value) : printValue(nullptr);\n"
                   "}\n"
                   "\n"
                   "template<class T>\n"
                   "void printValue(const std::unique_ptr<T>& value) {\n"
                   "    value ? printValue(*value) : printValue(nullptr);\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\", make_table(\"users\", make_column(\"a\", &User::a)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.replace(User{"
                << rowValue << "});\n";
        for (const auto& statement: selectStatements) {
            program << "    {\n        " << statement << "\n        printValue(rows.at(0));\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";
        return program.str();
    }

    /**
     *  Compiles and links that program against sqlite_orm, runs it and returns one line per
     *  statement. Generated code that compiles can still hand the caller a wrong value —
     *  sqlite_orm reports the result type of an expression on its own — so only running it pins
     *  down what a user sees.
     */
    std::vector<std::string> selectedValues(const std::vector<std::string>& selectStatements,
                                            std::string_view fieldType = "int",
                                            std::string_view rowValue = "7") {
        const TempBuildDir dir;
        const std::filesystem::path cpppath =
            dir.write("check.cpp", selectsProgramSource(selectStatements, fieldType, rowValue));
        const std::filesystem::path binpath = dir.file("check");
        const std::filesystem::path outpath = dir.file("check.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> values;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                values.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated selects failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return values;
    }

    /**
     *  Compiles a program around the generated select statements without running it, for
     *  statements SQLite prepares only against a table this harness cannot make: a MATCH needs an
     *  FTS table and a window function is refused in a WHERE, while both are stored in a schema
     *  `--db` reads. Compiling is what they have to prove — `or_()`, `and_()` and `operator&&`
     *  decide by the operand types, and a pair they reject takes the whole header down with it.
     */
    void requireSelectsCompile(const std::vector<std::string>& selectStatements,
                               std::string_view fieldType = "int",
                               std::string_view rowValue = "7") {
        const TempBuildDir dir;
        const std::filesystem::path cpppath =
            dir.write("check.cpp", selectsProgramSource(selectStatements, fieldType, rowValue));

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand() << " -fsyntax-only " << cpppath.string() << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        if (exitCode != 0) {
            WARN("fsyntax-only failed (exit " << exitCode << "); ensure c++ and sqlite_orm headers are usable");
        }
        REQUIRE(exitCode == 0);
    }

    /**
     *  Syntax-checks the generated select statements with `int64_t` naming `int64Spelling`, and
     *  returns the compiler's exit status. Which type `int64_t` is differs by platform — a `long`
     *  where the tests run, a `long long` on macOS — and so does the type C++ gives a 64-bit
     *  constant, so a pair of bounds that deduces one `T` here can be two types there. The alias
     *  stands in for the platform: the generated code names `int64_t` unqualified, and inside the
     *  namespace that name is whichever of the two types the probe asks for.
     *
     *  `callerDeclarations` stands for the caller himself, who declares the `bindParamN` variables
     *  the generated code names before he runs the statement; inside the namespace those
     *  declarations name `int64_t` the same way the generated code does.
     */
    int compilesWithInt64Spelled(const std::vector<std::string>& selectStatements,
                                 std::string_view int64Spelling,
                                 std::string_view callerDeclarations = "") {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <optional>\n"
                   "\n"
                   "struct User {\n"
                   "    long long a{};\n"
                   "};\n"
                   "\n"
                   "namespace probe {\n"
                   "    using int64_t = "
                << int64Spelling
                << ";\n"
                   "    using namespace sqlite_orm;\n"
                   "\n";
        const std::string declarations =
            callerDeclarations.empty() ? std::string{} : "        " + std::string(callerDeclarations) + "\n";
        for (std::size_t index = 0; index < selectStatements.size(); ++index) {
            program << "    void statement" << index
                    << "() {\n"
                       "        auto storage = make_storage(\"\", make_table(\"users\", make_column(\"a\", "
                       "&User::a)));\n"
                    << declarations << "        " << selectStatements[index]
                    << "\n"
                       "        (void)rows;\n"
                       "    }\n";
        }
        program << "}  // namespace probe\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("check.cpp", program.str());

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand() << " -fsyntax-only -w " << cpppath.string() << " > /dev/null 2>&1";
        return TempBuildDir::run(cmd.str());
    }

    /**
     *  Builds a program around the generated INSERT statements for a one-column `t` table whose
     *  field is `std::optional<fieldType>`, or a bare `fieldType` for the NOT NULL column
     *  `nullable` stands for, compiles and links it against sqlite_orm, runs it and returns
     *  `typeof(x)|x` for every row, the way SQLite reports what it stored. An insert that carries
     *  its value through the struct field converts it on the way in, so only running the code
     *  shows which value reached the database.
     */
    std::vector<std::string> insertedColumnRows(const std::vector<std::string>& insertStatements,
                                                std::string_view fieldType,
                                                bool nullable = true) {
        const std::string fieldDeclaration =
            nullable ? "std::optional<" + std::string(fieldType) + "> x;" : std::string(fieldType) + " x{};";
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <cstdint>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "\n"
                   "struct T {\n"
                   "    "
                << fieldDeclaration
                << "\n"
                   "};\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\", make_table(\"t\", make_column(\"x\", &T::x)));\n"
                   "    storage.sync_schema();\n";
        for (const auto& statement: insertStatements) {
            program << "    " << statement << "\n";
        }
        program << "    for(auto& row: storage.select(columns(typeof_(&T::x), cast<std::string>(&T::x)))) {\n"
                   "        std::cout << std::get<0>(row) << '|' << std::get<1>(row) << '\\n';\n"
                   "    }\n"
                   "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("insert.cpp", program.str());
        const std::filesystem::path binpath = dir.file("insert");
        const std::filesystem::path outpath = dir.file("insert.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated inserts failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  Builds a program around the generated select statements over a three-row `users` table,
     *  compiles and links it against sqlite_orm, runs it and returns the rows each statement came
     *  back with, comma separated. The row count alone does not pin an OFFSET down — a dropped
     *  `offset(...)` leaves `LIMIT 1, 2` with the two rows it should have, just the wrong two — so
     *  the values are what is compared.
     */
    std::vector<std::string> selectedRowValues(const std::vector<std::string>& selectStatements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "\n"
                   "struct Users {\n"
                   "    int a = 0;\n"
                   "};\n"
                   "\n"
                   "template<class T>\n"
                   "void printValue(const T& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   // A scalar subquery that may answer no row is read back through an optional.
                   "template<class T>\n"
                   "void printValue(const std::optional<T>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   // `abs(...)`, `max(...)` and their kind answer through a `std::unique_ptr`.
                   "template<class T>\n"
                   "void printValue(const std::unique_ptr<T>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\", make_table(\"users\", make_column(\"a\", &Users::a)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.replace(Users{1});\n"
                   "    storage.replace(Users{2});\n"
                   "    storage.replace(Users{3});\n";
        for (const auto& statement: selectStatements) {
            program << "    {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator;\n"
                       "            printValue(row);\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("limits.cpp", program.str());
        const std::filesystem::path binpath = dir.file("limits");
        const std::filesystem::path outpath = dir.file("limits.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated selects failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  The schema `correlatedRowValues` runs statements over: every name `u` declares differs
     *  from the ones `t` does, so a name of a subquery over `u` that `u` does not declare is a
     *  correlated reference to `t`.
     */
    constexpr std::string_view correlatedSchema = "CREATE TABLE t (\"Id\" INTEGER, [Name] TEXT, PRIMARY KEY(ID)); "
                                                  "CREATE TABLE u (uid INTEGER, \"TId\" INTEGER); ";

    /**
     *  Builds a program around generated statements over `correlatedSchema`, with `t` holding
     *  (1, 'orig1'), (2, 'orig2'), (3, 'orig3') and `u` holding (100, 1), (200, 2), (300, 7),
     *  compiles and links it against sqlite_orm, runs it and returns the rows each statement came
     *  back with, comma separated, a NULL as `NULL`.
     */
    std::vector<std::string> correlatedRowValues(const std::vector<std::string>& statements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "\n"
                   "struct T {\n"
                   "    std::optional<int64_t> Id;\n"
                   "    std::optional<std::string> Name;\n"
                   "};\n"
                   "\n"
                   "struct U {\n"
                   "    std::optional<int64_t> uid;\n"
                   "    std::optional<int64_t> TId;\n"
                   "};\n"
                   "\n"
                   // A column of a CTE over an expression is read back as the expression's
                   // type, with no optional around it.
                   "template<class V>\n"
                   "void printValue(const V& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::optional<V>& value) {\n"
                   "    if(value) {\n"
                   "        std::cout << *value;\n"
                   "    } else {\n"
                   "        std::cout << \"NULL\";\n"
                   "    }\n"
                   "}\n"
                   "\n"
                   // `asterisk<cte_0>()` over a CTE of one column reads its row as a tuple of one.
                   "template<class V>\n"
                   "void printValue(const std::tuple<V>& value) {\n"
                   "    printValue(std::get<0>(value));\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\",\n"
                   "        make_table(\"t\", make_column(\"Id\", &T::Id), make_column(\"Name\", &T::Name), "
                   "primary_key(&T::Id)),\n"
                   "        make_table(\"u\", make_column(\"uid\", &U::uid), make_column(\"TId\", &U::TId)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.replace(T{1, \"orig1\"});\n"
                   "    storage.replace(T{2, \"orig2\"});\n"
                   "    storage.replace(T{3, \"orig3\"});\n"
                   "    storage.insert(into<U>(), columns(&U::uid, &U::TId), values(std::make_tuple(100, 1), "
                   "std::make_tuple(200, 2), std::make_tuple(300, 7)));\n";
        for (const auto& statement: statements) {
            program << "    {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator;\n"
                       "            printValue(row);\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("correlated.cpp", program.str());
        const std::filesystem::path binpath = dir.file("correlated");
        const std::filesystem::path outpath = dir.file("correlated.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated statements failed (exit " << exitCode
                                                                   << "); ensure c++, sqlite_orm headers and "
                                                                      "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  Builds a program around generated select statements over `t(b TEXT, c TEXT)` holding the
     *  one row ('x', NULL) and `u(b TEXT)` holding the one row (NULL), compiles and links it
     *  against sqlite_orm, runs it and returns the rows each statement came back with, comma
     *  separated, a NULL as `NULL`.
     */
    std::vector<std::string> twoTableRowValues(const std::vector<std::string>& statements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "#include <string>\n"
                   "\n"
                   "struct T {\n"
                   "    std::optional<std::string> b;\n"
                   "    std::optional<std::string> c;\n"
                   "};\n"
                   "\n"
                   "struct U {\n"
                   "    std::optional<std::string> b;\n"
                   "};\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const V& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::optional<V>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\",\n"
                   "        make_table(\"t\", make_column(\"b\", &T::b), make_column(\"c\", &T::c)),\n"
                   "        make_table(\"u\", make_column(\"b\", &U::b)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.insert(T{\"x\", std::nullopt});\n"
                   "    storage.insert(U{std::nullopt});\n";
        for (const auto& statement: statements) {
            program << "    {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator;\n"
                       "            printValue(row);\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("two_tables.cpp", program.str());
        const std::filesystem::path binpath = dir.file("two_tables");
        const std::filesystem::path outpath = dir.file("two_tables.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated selects failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  The schema `usersOrdersRowValues` runs statements over: `users` and `orders` share the column
     *  `name`, the one a USING or a NATURAL join merges.
     */
    constexpr std::string_view usersOrdersSchema =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, tag TEXT); "
        "CREATE TABLE orders (oid INTEGER PRIMARY KEY, uid INTEGER, name TEXT, amount INTEGER); ";

    /**
     *  Builds a program around generated statements over `usersOrdersSchema`, with `users` holding
     *  (1, 'a', 't1'), (2, 'b', 't2'), (3, 'c', NULL) and `orders` holding (10, 1, 'a', 5),
     *  (11, 2, 'b', 7), (12, 1, 'a', 9), compiles and links it against sqlite_orm, runs it and returns
     *  the rows each statement came back with: the columns of a row `|` separated, as sqlite3 prints
     *  them, the rows comma separated, a NULL as `NULL`.
     */
    std::vector<std::string> usersOrdersRowValues(const std::vector<std::string>& statements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "#include <string>\n"
                   "#include <tuple>\n"
                   "\n"
                   "struct Users {\n"
                   "    std::optional<int64_t> id;\n"
                   "    std::optional<std::string> name;\n"
                   "    std::optional<std::string> tag;\n"
                   "};\n"
                   "\n"
                   "struct Orders {\n"
                   "    std::optional<int64_t> oid;\n"
                   "    std::optional<int64_t> uid;\n"
                   "    std::optional<std::string> name;\n"
                   "    std::optional<int64_t> amount;\n"
                   "};\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const V& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::optional<V>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   "template<class... V>\n"
                   "void printValue(const std::tuple<V...>& value) {\n"
                   "    const char* separator = \"\";\n"
                   "    std::apply([&](const auto&... column) {\n"
                   "        ((std::cout << separator, printValue(column), separator = \"|\"), ...);\n"
                   "    }, value);\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\",\n"
                   "        make_table(\"users\", make_column(\"id\", &Users::id, primary_key()), "
                   "make_column(\"name\", &Users::name), make_column(\"tag\", &Users::tag)),\n"
                   "        make_table(\"orders\", make_column(\"oid\", &Orders::oid, primary_key()), "
                   "make_column(\"uid\", &Orders::uid), make_column(\"name\", &Orders::name), "
                   "make_column(\"amount\", &Orders::amount)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.replace(Users{1, \"a\", \"t1\"});\n"
                   "    storage.replace(Users{2, \"b\", \"t2\"});\n"
                   "    storage.replace(Users{3, \"c\", std::nullopt});\n"
                   "    storage.replace(Orders{10, 1, \"a\", 5});\n"
                   "    storage.replace(Orders{11, 2, \"b\", 7});\n"
                   "    storage.replace(Orders{12, 1, \"a\", 9});\n";
        for (const auto& statement: statements) {
            program << "    {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator;\n"
                       "            printValue(row);\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("users_orders.cpp", program.str());
        const std::filesystem::path binpath = dir.file("users_orders");
        const std::filesystem::path outpath = dir.file("users_orders.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated statements failed (exit " << exitCode
                                                                   << "); ensure c++, sqlite_orm headers and "
                                                                      "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  Builds a program around generated select statements over `t(i INTEGER NOT NULL, bo
     *  BOOLEAN)` holding the one row (7, NULL), compiles and links it against sqlite_orm, runs it
     *  and returns the value each statement came back with, a NULL as `NULL`.
     */
    std::vector<std::string> integerBesideBooleanValues(const std::vector<std::string>& statements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "\n"
                   "struct T {\n"
                   "    int64_t i = 0;\n"
                   "    std::optional<bool> bo;\n"
                   "};\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const V& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::optional<V>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\", make_table(\"t\", make_column(\"i\", &T::i), "
                   "make_column(\"bo\", &T::bo)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.insert(T{7, std::nullopt});\n";
        for (const auto& statement: statements) {
            program << "    {\n        " << statement
                    << "\n        printValue(rows.at(0));\n        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("integer_bool.cpp", program.str());
        const std::filesystem::path binpath = dir.file("integer_bool");
        const std::filesystem::path outpath = dir.file("integer_bool.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> values;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                values.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated selects failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return values;
    }

    /**
     *  The schema `leftJoinRowValues` runs statements over: the columns of `u` are NOT NULL, and a
     *  LEFT JOIN reads them back as NULL in a row of `t` with no match all the same. The `id` of
     *  either table is its rowid alias, a `std::optional<int64_t>` as the generated struct has it.
     */
    constexpr std::string_view leftJoinSchema =
        "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";

    /**
     *  Builds a program around generated select statements over `leftJoinSchema`, with `t` holding
     *  (1, NULL, NULL) and (2, 7, 'xyz') and `u` holding (7, 3, 'yy') — the first row of `t` has
     *  no match in `u` over `u.id = t.a` —, compiles and links it against sqlite_orm, runs it and
     *  returns the rows each statement came back with, comma separated, the columns of a row `|`
     *  separated, a NULL as `NULL`.
     */
    std::vector<std::string> leftJoinRowValues(const std::vector<std::string>& statements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <cstdio>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "#include <string>\n"
                   "#include <tuple>\n"
                   "#include <vector>\n"
                   "\n"
                   "struct T {\n"
                   "    std::optional<int64_t> id;\n"
                   "    std::optional<int64_t> a;\n"
                   "    std::optional<std::string> b;\n"
                   "};\n"
                   "\n"
                   "struct U {\n"
                   "    std::optional<int64_t> id;\n"
                   "    int64_t x = 0;\n"
                   "    std::string y;\n"
                   "};\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const V& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   // A blob is printed the way sqlite3 quotes one, so that an empty one read back
                   // for a NULL is told apart from it.
                   "void printValue(const std::vector<char>& value) {\n"
                   "    std::cout << \"x'\";\n"
                   "    for(unsigned char byte: value) {\n"
                   "        char digits[3];\n"
                   "        std::snprintf(digits, sizeof(digits), \"%02X\", byte);\n"
                   "        std::cout << digits;\n"
                   "    }\n"
                   "    std::cout << \"'\";\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::optional<V>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   // `sum(...)`, `max(...)` and their kind answer through a `std::unique_ptr`.
                   "template<class V>\n"
                   "void printValue(const std::unique_ptr<V>& value) {\n"
                   "    value ? printValue(*value) : void(std::cout << \"NULL\");\n"
                   "}\n"
                   "\n"
                   "template<class... V>\n"
                   "void printValue(const std::tuple<V...>& value) {\n"
                   "    const char* separator = \"\";\n"
                   "    std::apply([&](const auto&... column) {\n"
                   "        ((std::cout << separator, printValue(column), separator = \"|\"), ...);\n"
                   "    }, value);\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\",\n"
                   "        make_table(\"t\", make_column(\"id\", &T::id, primary_key()), make_column(\"a\", &T::a), "
                   "make_column(\"b\", &T::b)),\n"
                   "        make_table(\"u\", make_column(\"id\", &U::id, primary_key()), make_column(\"x\", &U::x), "
                   "make_column(\"y\", &U::y)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.replace(T{1, std::nullopt, std::nullopt});\n"
                   "    storage.replace(T{2, 7, \"xyz\"});\n"
                   "    storage.replace(U{7, 3, \"yy\"});\n";
        for (const auto& statement: statements) {
            program << "    {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator;\n"
                       "            printValue(row);\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("left_join.cpp", program.str());
        const std::filesystem::path binpath = dir.file("left_join");
        const std::filesystem::path outpath = dir.file("left_join.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated selects failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  Builds the generated `make_storage` of a single CREATE TABLE, compiles and links it against
     *  sqlite_orm, runs `sync_schema()` and returns one line per probe value saying whether an
     *  insert of it was accepted, followed by the CHECK clause SQLite stored. The generated storage
     *  is given the file database the schema is read back out of. A CHECK constraint is the slot
     *  where the serialized SQL is the whole product — it goes into the schema and SQLite enforces
     *  it from then on, with no C++ term left to hold the grouping — so only what `sqlite_master`
     *  comes back with pins that grouping down.
     */
    std::vector<std::string> checkConstraintBehaviour(const std::string& generatedCode,
                                                      const std::vector<std::string>& probeValues) {
        const TempBuildDir dir;
        const std::filesystem::path databasePath = dir.file("check.sqlite3");

        const std::string inMemory = "make_storage(\"\"";
        const std::size_t storageAt = generatedCode.find(inMemory);
        REQUIRE(storageAt != std::string::npos);
        std::string storageDefinition = generatedCode;
        storageDefinition.replace(storageAt, inMemory.size(), "make_storage(\"" + databasePath.generic_string() + "\"");

        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <sqlite3.h>\n"
                   "#include <cstdint>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "\n"
                   "using namespace sqlite_orm;\n"
                   "\n"
                << storageDefinition
                << "\n"
                   "\n"
                   "int main() {\n"
                   "    storage.sync_schema();\n";
        for (const auto& probeValue: probeValues) {
            program << "    try {\n"
                       "        storage.insert(T{"
                    << probeValue
                    << "});\n"
                       "        std::cout << \""
                    << probeValue
                    << " accepted\" << '\\n';\n"
                       "    } catch(const std::system_error&) {\n"
                       "        std::cout << \""
                    << probeValue
                    << " rejected\" << '\\n';\n"
                       "    }\n";
        }
        // The schema text is read through the C API, so that what is compared is what SQLite stored
        // and not what sqlite_orm would print for it.
        program << "    sqlite3* db = nullptr;\n"
                   "    sqlite3_open(\""
                << databasePath.generic_string()
                << "\", &db);\n"
                   "    sqlite3_stmt* statement = nullptr;\n"
                   "    sqlite3_prepare_v2(db, \"SELECT sql FROM sqlite_master WHERE name = 't'\", -1, &statement, "
                   "nullptr);\n"
                   "    while(sqlite3_step(statement) == SQLITE_ROW) {\n"
                   "        std::cout << reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)) << '\\n';\n"
                   "    }\n"
                   "    sqlite3_finalize(statement);\n"
                   "    sqlite3_close(db);\n"
                   "    return 0;\n"
                   "}\n";

        const std::filesystem::path cpppath = dir.write("check.cpp", program.str());
        const std::filesystem::path binpath = dir.file("check");
        const std::filesystem::path outpath = dir.file("check.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> lines;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                lines.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated CHECK constraint failed (exit "
                 << exitCode << "); ensure c++, sqlite_orm headers and libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return lines;
    }

    /**
     *  Builds a program around the generated select statements over a two-row FTS5 `docs` table,
     *  a plain `t(id, n)` and a plain `u(m)`, both holding the same two texts (a `T` row prints
     *  its `id`), compiles and links it against sqlite_orm, runs it and returns the rows each
     *  statement came back with, comma separated, or `throws` for a statement SQLite refuses. An FTS table is what
     *  a MATCH needs to run at all, and a statement whose table is named inside the MATCH alone
     *  went out with no FROM and threw where SQLite answers rows.
     */
    std::vector<std::string> ftsSelectedRowValues(const std::vector<std::string>& selectStatements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <iostream>\n"
                   "#include <string>\n"
                   "#include <system_error>\n"
                   "\n"
                   "struct Docs {\n"
                   "    std::string body;\n"
                   "};\n"
                   "\n"
                   "struct T {\n"
                   "    int64_t id = 0;\n"
                   "    std::string n;\n"
                   "};\n"
                   "\n"
                   "struct U {\n"
                   "    std::string m;\n"
                   "};\n"
                   "\n"
                   "std::ostream& operator<<(std::ostream& stream, const Docs& docs) {\n"
                   "    return stream << docs.body;\n"
                   "}\n"
                   "\n"
                   "std::ostream& operator<<(std::ostream& stream, const T& t) {\n"
                   "    return stream << t.id;\n"
                   "}\n"
                   "\n"
                   "std::ostream& operator<<(std::ostream& stream, const std::tuple<int64_t, std::string>& row) {\n"
                   "    return stream << std::get<0>(row);\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\", make_virtual_table<Docs>(\"docs\", "
                   "using_fts5(make_column(\"body\", &Docs::body))), make_table(\"t\", "
                   "make_column(\"id\", &T::id, primary_key()), make_column(\"n\", &T::n)), make_table(\"u\", "
                   "make_column(\"m\", &U::m)));\n"
                   "    storage.sync_schema();\n"
                   "    storage.replace(Docs{\"hello world\"});\n"
                   "    storage.replace(Docs{\"bye\"});\n"
                   "    storage.replace(T{1, \"hello world\"});\n"
                   "    storage.replace(T{2, \"bye\"});\n"
                   "    storage.insert(U{\"hello world\"});\n"
                   "    storage.insert(U{\"bye\"});\n";
        for (const auto& statement: selectStatements) {
            program << "    try {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator << row;\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n"
                       "    } catch(const std::system_error&) {\n"
                       "        std::cout << \"throws\" << '\\n';\n"
                       "    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("fts.cpp", program.str());
        const std::filesystem::path binpath = dir.file("fts");
        const std::filesystem::path outpath = dir.file("fts.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> rows;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                rows.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated FTS selects failed (exit " << exitCode
                                                                    << "); ensure c++, sqlite_orm headers and "
                                                                       "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return rows;
    }

    /**
     *  Builds a program around generated select statements that name no table, in a translation
     *  unit that includes <cmath>, <cstdio> and <cstdlib> beside the sqlite_orm header the way a
     *  consumer's often does, compiles and links it against sqlite_orm, runs it and returns, for
     *  every statement, the SQL sqlite_orm hands SQLite followed by the rows it came back with,
     *  comma separated, a NULL as `NULL` (`abs()` is read back through a `std::unique_ptr<double>`).
     *  The SQL is what tells a call SQLite runs from a C
     *  function of the same name that C++ ran before SQLite saw anything: both can answer the
     *  same value, and only one of them is the query that was written.
     */
    std::vector<std::string> executedQueriesAndRows(const std::vector<std::string>& selectStatements) {
        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <cmath>\n"
                   "#include <cstdio>\n"
                   "#include <cstdlib>\n"
                   "#include <iostream>\n"
                   "#include <memory>\n"
                   "#include <optional>\n"
                   "#include <string_view>\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const V& value) {\n"
                   "    std::cout << value;\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::optional<V>& value) {\n"
                   "    if(value) {\n"
                   "        std::cout << *value;\n"
                   "    } else {\n"
                   "        std::cout << \"NULL\";\n"
                   "    }\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void printValue(const std::unique_ptr<V>& value) {\n"
                   "    if(value) {\n"
                   "        std::cout << *value;\n"
                   "    } else {\n"
                   "        std::cout << \"NULL\";\n"
                   "    }\n"
                   "}\n"
                   "\n"
                   "int main() {\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\"\", will_run_query([](std::string_view sql) {\n"
                   "        std::cout << sql << '\\n';\n"
                   "    }));\n";
        for (const auto& statement: selectStatements) {
            program << "    {\n        " << statement
                    << "\n        const char* separator = \"\";\n"
                       "        for(const auto& row: rows) {\n"
                       "            std::cout << separator;\n"
                       "            printValue(row);\n"
                       "            separator = \",\";\n"
                       "        }\n"
                       "        std::cout << '\\n';\n    }\n";
        }
        program << "    return 0;\n"
                   "}\n";

        const TempBuildDir dir;
        const std::filesystem::path cpppath = dir.write("queries.cpp", program.str());
        const std::filesystem::path binpath = dir.file("queries");
        const std::filesystem::path outpath = dir.file("queries.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> lines;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                lines.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated selects failed (exit " << exitCode
                                                                << "); ensure c++, sqlite_orm headers and "
                                                                   "libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return lines;
    }

}  // namespace

// The generated code used to read every negative numeric literal back as 0: the SQL was right, but
// sqlite_orm's unary_minus_t reported a wrong result type for it. Expected values checked against
// sqlite3 3.51 (the single row holds a = 7).
TEST_CASE("runtime: generated negative literals keep their value") {
    const std::vector<std::string> statements{
        generate("SELECT -2;"),
        generate("SELECT 100 / -2;"),
        generate("SELECT -2 + 3;"),
        generate("SELECT - -3;"),
        generate("SELECT - - -3;"),
        generate("SELECT -2.5;"),
        generate("SELECT a * -2;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(-2);",
                              "auto rows = storage.select(as_optional(c(100) / -2));",
                              "auto rows = storage.select(c(-2) + 3);",
                              "auto rows = storage.select(-(-3));",
                              "auto rows = storage.select(-(-(-3)));",
                              "auto rows = storage.select(-2.5);",
                              "auto rows = storage.select(as_optional(c(&User::a) * -2));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"-2", "-50", "1", "3", "-3", "-2.5", "-14"});
}

// The int64 minimum reaches the caller as the INTEGER SQLite reads it as, both on its own and from
// a CASE that sits next to a REAL branch, and a second sign as the REAL it leaves. sqlite3 3.51
// answers -9223372036854775808 (integer), -9223372036854775808 (integer) and 9.22337203685478e+18
// (real) for these with a = 7.
TEST_CASE("runtime: the int64 minimum keeps its value") {
    const std::vector<std::string> statements{
        generate("SELECT -9223372036854775808;"),
        generate("SELECT CASE WHEN a < 0 THEN 1.5 ELSE -9223372036854775808 END;"),
        generate("SELECT -(-9223372036854775808) = 9223372036854775808;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select((-9223372036854775807 - 1));",
                              "auto rows = storage.select(case_<std::string>().when(c(&User::a) < 0, then(1.5))"
                              ".else_((-9223372036854775807 - 1)).end());",
                              "auto rows = storage.select(c(-(-9223372036854775808.0)) == 9223372036854775808.0);",
                          });
    REQUIRE(selectedValues(statements) ==
            std::vector<std::string>{"-9223372036854775808", "-9223372036854775808", "1"});
}

// A negation over anything but a numeric constant is generated as a subtraction from zero, which
// SQLite computes exactly like the negation. Expected values checked against sqlite3 3.51 (the
// single row holds a = 7), where the unary form these replace reads every one of them back as 0
// and throws outright over a column.
TEST_CASE("runtime: a negation over a general operand keeps its value") {
    const std::vector<std::string> statements{
        generate("SELECT -(2+3);"),
        generate("SELECT - ~2;"),
        generate("SELECT -length('abc');"),
        generate("SELECT -CAST(1 AS INTEGER);"),
        generate("SELECT 1 - -(2+3);"),
        generate("SELECT -a;"),
        generate("SELECT -(a+1);"),
        generate("SELECT - -a;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select((c(0) - (c(2) + 3)));",
                              "auto rows = storage.select((c(0) - (~c(2))));",
                              "auto rows = storage.select((c(0) - (length(\"abc\"))));",
                              "auto rows = storage.select((c(0) - (cast<int64_t>(1))));",
                              "auto rows = storage.select(c(1) - (c(0) - (c(2) + 3)));",
                              "auto rows = storage.select(as_optional((c(0) - c(&User::a))));",
                              "auto rows = storage.select(as_optional((c(0) - (c(&User::a) + 1))));",
                              "auto rows = storage.select(as_optional((c(0) - (c(0) - c(&User::a)))));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"-5", "3", "-3", "-1", "6", "-7", "-8", "7"});
}

// `case_<int>()` truncates the branch value the way the field inferred for it would: the result
// type the CASE is generated with comes from the same inference. Expected values checked against
// sqlite3 3.51 (the single row holds a = 7).
TEST_CASE("runtime: a CASE branch beyond int32 keeps its value") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN a > 0 THEN 3000000000 ELSE 0 END;"),
        generate("SELECT CASE WHEN a > 0 THEN -3000000000 ELSE 0 END;"),
        generate("SELECT CASE WHEN a > 0 THEN 9223372036854775807 ELSE 0 END;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(case_<int64_t>().when(c(&User::a) > 0, then(3000000000)).else_(0).end());",
                "auto rows = storage.select(case_<int64_t>().when(c(&User::a) > 0, then(-3000000000)).else_(0).end());",
                "auto rows = storage.select(case_<int64_t>().when(c(&User::a) > 0, "
                "then(9223372036854775807)).else_(0).end());",
            });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"3000000000", "-3000000000", "9223372036854775807"});
}

// C++ groups the emitted operators by its own precedence, so a nested operand that would regroup
// there carries parentheses. Without them `1 - (2 - 3)` came out as `c(1) - c(2) - 3` and the
// program printed -4 where SQLite computes 2. Expected values checked against sqlite3 3.51 (the
// single row holds a = 7). The CAST around the `6 | 3 & 5` statement is the int64 widening of
// "runtime: a bitwise result column reads the whole int64 back", which leaves the value alone.
TEST_CASE("runtime: a nested operand keeps the value its SQL grouping has") {
    const std::vector<std::string> statements{
        generate("SELECT 1 - (2 - 3);"),
        generate("SELECT 20 / (4 / 2);"),
        generate("SELECT 10 % (7 % 4);"),
        generate("SELECT (1 + 2) * 3;"),
        generate("SELECT 4 & 2 < 3;"),
        generate("SELECT 6 | 3 & 5;"),
        generate("SELECT a - (a - 1);"),
        generate("SELECT 1 - 2 - 3;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(c(1) - (c(2) - 3));",
                              "auto rows = storage.select(as_optional(c(20) / (c(4) / 2)));",
                              "auto rows = storage.select(as_optional(c(10) % (c(7) % 4)));",
                              "auto rows = storage.select((c(1) + 2) * 3);",
                              "auto rows = storage.select((c(4) & 2) < 3);",
                              "auto rows = storage.select(cast<int64_t>((c(6) | 3) & 5));",
                              "auto rows = storage.select(as_optional(c(&User::a) - (c(&User::a) - 1)));",
                              "auto rows = storage.select(c(1) - 2 - 3);",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"2", "10", "1", "9", "1", "5", "1", "-4"});
}

// The object form of an insert sends every value through a struct field, so a literal SQLite keeps
// a REAL reached an INTEGER column as garbage: `T{99999999999999999999.0}` stored
// `integer|-9223372036854775808` (converting an out-of-range double to an int64_t is undefined),
// and before the literal itself was widened it stored `integer|7766279631452241919`. Spelling the
// column list out binds the value and leaves the affinity to SQLite. Expected rows checked against
// sqlite3 3.51 with the same three INSERT statements.
TEST_CASE("runtime: an INSERT value out of reach of its column field keeps the value SQLite stores") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x INTEGER); INSERT INTO t VALUES (99999999999999999999);").code,
        generateLastOfBatch("CREATE TABLE t(x INTEGER); INSERT INTO t VALUES (1.5);").code,
        generateLastOfBatch("CREATE TABLE t(x INTEGER); INSERT INTO t VALUES (-9223372036854775808);").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(99999999999999999999.0)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1.5)));",
                "storage.insert(T{(-9223372036854775807 - 1)});",
            });
    REQUIRE(insertedColumnRows(statements, "int64_t") ==
            std::vector<std::string>{"real|1.0e+20", "real|1.5", "integer|-9223372036854775808"});
}

// The `bool` field of a BOOLEAN column reaches even less far: the object form made every one of
// these values 1. sqlite3 3.51 stores `real|1.0e+20`, `real|1.5` and `integer|2` for the same
// statements over `t(x BOOLEAN)`, and the same three rows for `t(x INTEGER)` — both affinities
// leave a value they cannot hold losslessly a REAL — which is what sqlite_orm declares a `bool`
// field as.
TEST_CASE("runtime: an INSERT value out of reach of a bool field keeps the value SQLite stores") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (99999999999999999999);").code,
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (1.5);").code,
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (2.0);").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(99999999999999999999.0)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1.5)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(2.0)));",
            });
    REQUIRE(insertedColumnRows(statements, "bool") ==
            std::vector<std::string>{"real|1.0e+20", "real|1.5", "integer|2"});
}

// A whole number is out of reach of a `bool` field as soon as it is neither 0 nor 1, and the
// NUMERIC affinity of a BOOLEAN column keeps every one of these as SQLite typed it. Expected rows
// checked against sqlite3 3.51 with the same five INSERT statements over `t(x BOOLEAN)`.
TEST_CASE("runtime: an INSERT of a whole number no bool holds keeps the value SQLite stores") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (5);").code,
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (9223372036854775807);").code,
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (1_0);").code,
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (0xFFFFFFFFFFFFFFFF);").code,
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN); INSERT INTO t VALUES (1);").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(5)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(9223372036854775807)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1'0)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(static_cast<int64_t>("
                "0xFFFFFFFFFFFFFFFF))));",
                "storage.insert(T{1});",
            });
    REQUIRE(
        insertedColumnRows(statements, "bool") ==
        std::vector<std::string>{"integer|5", "integer|9223372036854775807", "integer|10", "integer|-1", "integer|1"});
}

// The bare `bool` field of a NOT NULL column refuses the value at compile time rather than
// converting it — "narrowing conversion of '2' from 'int' to 'bool'" — so this one only builds
// through the column list. sqlite3 3.51 stores `integer|2`.
TEST_CASE("runtime: an INSERT of a whole number no bool holds into a NOT NULL BOOLEAN column") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x BOOLEAN NOT NULL); INSERT INTO t VALUES (2);").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(2)));",
                          });
    REQUIRE(insertedColumnRows(statements, "bool", false) == std::vector<std::string>{"integer|2"});
}

// A column with no type maps to a `std::vector<char>` field, which only a blob literal initializes:
// `CREATE TABLE ch(x); INSERT INTO ch VALUES (1);` generated `Ch{1}`, and a compiler said
// "could not convert '1' from 'int' to 'std::optional<std::vector<char> >'". SQLite stores a value
// of any storage class in such a column, so the column list is spelled out and the value bound as
// itself. Expected rows checked against sqlite3 3.51 with the same five INSERT statements.
TEST_CASE("runtime: an INSERT into a column with no type stores what SQLite stores") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x); INSERT INTO t VALUES (1);").code,
        generateLastOfBatch("CREATE TABLE t(x); INSERT INTO t VALUES (1.5);").code,
        generateLastOfBatch("CREATE TABLE t(x); INSERT INTO t VALUES ('a');").code,
        generateLastOfBatch("CREATE TABLE t(x); INSERT INTO t VALUES (X'41');").code,
        generateLastOfBatch("CREATE TABLE t(x); INSERT INTO t VALUES (1+1);").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1)));",
                              "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1.5)));",
                              "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(\"a\")));",
                              "storage.insert(T{std::vector<char>{'\\x41'}});",
                              "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(c(1) + 1)));",
                          });
    REQUIRE(insertedColumnRows(statements, "std::vector<char>") ==
            std::vector<std::string>{"integer|1", "real|1.5", "text|a", "blob|A", "integer|2"});
}

// The same mismatch the other way round: a number and a blob literal reach a `std::string` field
// only through the column list, where SQLite applies the TEXT affinity to the value it typed.
// Expected rows checked against sqlite3 3.51 with the same three INSERT statements.
TEST_CASE("runtime: an INSERT of a number into a TEXT column stores what SQLite stores") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x TEXT); INSERT INTO t VALUES (1);").code,
        generateLastOfBatch("CREATE TABLE t(x TEXT); INSERT INTO t VALUES (1.5);").code,
        generateLastOfBatch("CREATE TABLE t(x TEXT); INSERT INTO t VALUES (X'41');").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1.5)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(std::vector<char>{'\\x41'})));",
            });
    REQUIRE(insertedColumnRows(statements, "std::string") == std::vector<std::string>{"text|1", "text|1.5", "blob|A"});
}

// A NOT NULL REAL column has a bare `double` field, which the object form brace-initializes, and a
// braced initializer refuses an integer constant the `double` would round: `storage.insert(T{
// 9223372036854775807})` answered "narrowing conversion of '9223372036854775807' from 'long long
// int' to 'double'". Such a value goes through the column list, where SQLite applies the REAL
// affinity to the integer it typed. Expected rows checked against sqlite3 3.51 with the same four
// INSERT statements.
TEST_CASE("runtime: an INSERT of a whole number into a NOT NULL REAL column stores what SQLite stores") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE t(x REAL NOT NULL); INSERT INTO t VALUES (9223372036854775807);").code,
        generateLastOfBatch("CREATE TABLE t(x REAL NOT NULL); INSERT INTO t VALUES (9007199254740993);").code,
        generateLastOfBatch("CREATE TABLE t(x REAL NOT NULL); INSERT INTO t VALUES (1);").code,
        generateLastOfBatch("CREATE TABLE t(x REAL NOT NULL); INSERT INTO t VALUES (1.5);").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(9223372036854775807)));",
                "storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(9007199254740993)));",
                "storage.insert(T{1});",
                "storage.insert(T{1.5});",
            });
    REQUIRE(insertedColumnRows(statements, "double", false) ==
            std::vector<std::string>{"real|9.22337203685478e+18", "real|9.00719925474099e+15", "real|1.0", "real|1.5"});
}

// A LIMIT value is a whole expression in SQLite, and `LIMIT -1` is how it spells "no limit". The
// generator used to take an unsigned integer literal only, so it reported a parse error on the
// minus sign and emitted the same statement without any `limit(...)` at all. Expected counts
// checked against sqlite3 3.51 over the same three rows.
TEST_CASE("runtime: a generated LIMIT returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT a FROM users LIMIT -1;"),
        generate("SELECT a FROM users LIMIT 2;"),
        generate("SELECT a FROM users LIMIT 1 OFFSET -1;"),
        generate("SELECT a FROM users LIMIT -1 OFFSET 2;"),
        generate("SELECT a FROM users LIMIT 2 OFFSET 1;"),
        generate("SELECT a FROM users LIMIT 1, 2;"),
        generate("SELECT a FROM users LIMIT 2, 1;"),
        generate("SELECT a FROM users LIMIT 2 * 1;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(&Users::a, limit(-1));",
                              "auto rows = storage.select(&Users::a, limit(2));",
                              "auto rows = storage.select(&Users::a, limit(1, offset(-1)));",
                              "auto rows = storage.select(&Users::a, limit(-1, offset(2)));",
                              "auto rows = storage.select(&Users::a, limit(2, offset(1)));",
                              "auto rows = storage.select(&Users::a, limit(2, offset(1)));",
                              "auto rows = storage.select(&Users::a, limit(1, offset(2)));",
                              "auto rows = storage.select(&Users::a, limit(c(2) * 1));",
                          });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"1,2,3", "1,2", "1", "3", "2,3", "2,3", "3", "1,2"});
}

// sqlite_orm reports the result type of a binary operator from the operator alone — `double` for
// the arithmetic ones, `bool` for a comparison, `std::string` for `||` — so a NULL row reached the
// caller as 0 / false / "" whatever the SQL said. `as_optional` keeps the SQL and widens the type.
// Both expected rows checked against sqlite3 3.51 over `users(a INTEGER)` holding one row, NULL
// first and 7 second; on master every value of the NULL row reads back as 0.
TEST_CASE("runtime: a result column that can be NULL reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT a + 1;"),
        generate("SELECT a * 2;"),
        generate("SELECT a % 2;"),
        generate("SELECT 0 - a;"),
        generate("SELECT -a;"),
        generate("SELECT a > 0;"),
        generate("SELECT NULL + 1;"),
        generate("SELECT 1 / 0;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(c(&User::a) + 1));",
                              "auto rows = storage.select(as_optional(c(&User::a) * 2));",
                              "auto rows = storage.select(as_optional(c(&User::a) % 2));",
                              "auto rows = storage.select(as_optional(c(0) - &User::a));",
                              "auto rows = storage.select(as_optional((c(0) - c(&User::a))));",
                              "auto rows = storage.select(as_optional(c(&User::a) > 0));",
                              "auto rows = storage.select(as_optional(c(nullptr) + 1));",
                              "auto rows = storage.select(as_optional(c(1) / 0));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"8", "14", "1", "-7", "-7", "1", "NULL", "NULL"});
}

// COALESCE, IFNULL and IIF over conditions alone are typed `bool` by sqlite_orm, and a NULL row read
// back as 0 (card 641). Expected values checked against sqlite3 3.51 over `user(a INTEGER)` holding
// one row, NULL first and 7 second.
TEST_CASE("runtime: a coalesce, ifnull or iif over conditions alone reads the NULL back") {
    constexpr std::string_view schema = "CREATE TABLE user(a INTEGER); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT coalesce(a > 1, a < 0) FROM user;"),
        lastOf("SELECT ifnull(a > 1, a < 0) FROM user;"),
        lastOf("SELECT iif(a = 7, a > 1, a < 0) FROM user;"),
        lastOf("SELECT coalesce(a > 1, 0) FROM user;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(coalesce(c(&User::a) > 1, c(&User::a) < 0)));",
                              "auto rows = storage.select(as_optional(ifnull(c(&User::a) > 1, c(&User::a) < 0)));",
                              "auto rows = storage.select(as_optional(iif(c(&User::a) == 7, c(&User::a) > 1, "
                              "c(&User::a) < 0)));",
                              "auto rows = storage.select(coalesce(c(&User::a) > 1, 0));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "0"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"1", "1", "1", "1"});
}

// The same holds where an argument beside a condition is an operator or a call, typed `double` or
// `int` whatever NULL the row holds (card 641 review). Expected rows checked against sqlite3 3.51
// over `leftJoinSchema`.
TEST_CASE("runtime: a coalesce, ifnull or iif over operators and calls reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT coalesce(a + 1, a > 1) FROM t ORDER BY id;"),
        lastOf("SELECT coalesce(a > 1, a + 1) FROM t ORDER BY id;"),
        lastOf("SELECT coalesce(a + 0.5, a > 1) FROM t ORDER BY id;"),
        lastOf("SELECT coalesce(length(b), a > 1) FROM t ORDER BY id;"),
        lastOf("SELECT iif(a > 1, a + 1, a > 2) FROM t ORDER BY id;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(coalesce(c(&T::a) + 1, c(&T::a) > 1)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, c(&T::a) + 1)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(coalesce(c(&T::a) + 0.5, c(&T::a) > 1)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(coalesce(length(&T::b), c(&T::a) > 1)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(iif(c(&T::a) > 1, c(&T::a) + 1, c(&T::a) > 2)), "
                "order_by(&T::id));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,8", "NULL,1", "NULL,7.5", "NULL,3", "NULL,8"});
}

// sqlite_orm types `likely`, `unlikely` and `likelihood` as their first argument, so over a
// condition or a call typed without a NULL a NULL row read back as 0 (card 670). Over a nullable
// column the call is typed `std::optional` already and is left alone. Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a likely, unlikely or likelihood over a condition or a call reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT likely(a > 1) FROM t ORDER BY id;"),
        lastOf("SELECT likely(length(b)) FROM t ORDER BY id;"),
        lastOf("SELECT unlikely(a + 1) FROM t ORDER BY id;"),
        lastOf("SELECT likelihood(a > 1, 0.5) FROM t ORDER BY id;"),
        lastOf("SELECT likely(a) FROM t ORDER BY id;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(likely(c(&T::a) > 1)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(likely(length(&T::b))), order_by(&T::id));",
                "auto rows = storage.select(as_optional(unlikely(c(&T::a) + 1)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(likelihood(c(&T::a) > 1, 0.5)), order_by(&T::id));",
                "auto rows = storage.select(likely(&T::a), order_by(&T::id));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,1", "NULL,3", "NULL,8", "NULL,1", "NULL,7"});
}

// A NOT NULL column of the right side of a LEFT JOIN is NULL in a row with no match, so the schema
// does not rule a NULL out of a COALESCE or an IIF over one (card 641 review): the call was read
// back as the empty string. Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a coalesce or iif over NOT NULL columns of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT coalesce(u.x, u.y) FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT iif(t.a > 1, u.x, u.y) FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(coalesce<std::string>(&U::x, &U::y)), "
                              "left_join<U>(on(c(&U::id) == &T::a)), order_by(&T::id));",
                              "auto rows = storage.select(as_optional(iif<std::string>(c(&T::a) > 1, &U::x, &U::y)), "
                              "left_join<U>(on(c(&U::id) == &T::a)), order_by(&T::id));",
                          });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,3", "NULL,3"});
}

// A scalar subquery over a NOT NULL column is typed as that column, so beside a condition the call
// is typed without a NULL and read a NULL row back as 0 (card 671). Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`: the second statement reads the 3 of `u` where `a` is NULL.
TEST_CASE("runtime: a coalesce, ifnull or iif over a scalar subquery reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT coalesce(a > 1, (SELECT x FROM u WHERE id = 9)) FROM t ORDER BY id;"),
        lastOf("SELECT coalesce(a > 1, (SELECT x FROM u WHERE id = 7)) FROM t ORDER BY id;"),
        lastOf("SELECT ifnull(a > 10, (SELECT x FROM u WHERE u.id = t.a)) FROM t ORDER BY id;"),
        lastOf("SELECT iif(a = 7, a > 1, (SELECT x FROM u WHERE id = 9)) FROM t ORDER BY id;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, select(&U::x, "
                              "where(c(&U::id) == 9)))), from<T>(), order_by(&T::id));",
                              "auto rows = storage.select(as_optional(coalesce(c(&T::a) > 1, select(&U::x, "
                              "where(c(&U::id) == 7)))), from<T>(), order_by(&T::id));",
                              "auto rows = storage.select(as_optional(ifnull(c(&T::a) > 10, select(&U::x, from<U>(), "
                              "where(c(&U::id) == &T::a)))), from<T>(), order_by(&T::id));",
                              "auto rows = storage.select(as_optional(iif(c(&T::a) == 7, c(&T::a) > 1, select(&U::x, "
                              "where(c(&U::id) == 9)))), from<T>(), order_by(&T::id));",
                          });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1", "3,1", "NULL,0", "NULL,1"});
}

// A NOT NULL column read off the right side of a LEFT JOIN is NULL in a row with no match (card
// 669): `&U::y` read it back as "" and `&U::x` as 0. Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL column of the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT u.y FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT x FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT v.y FROM t LEFT OUTER JOIN u AS v ON v.id = t.a ORDER BY t.id;"),
        lastOf("SELECT lag(u.x, 1, 0) OVER (ORDER BY t.id) FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT u.x FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)), "
                "order_by(&T::id));",
                "auto rows = storage.select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)), "
                "order_by(&T::id));",
                "auto rows = storage.select(as_optional(alias_column<alias_a<U>>(&U::y)), "
                "left_outer_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a)), order_by(&T::id));",
                "auto rows = storage.select(as_optional(lag(&U::x, 1, 0).over(order_by(&T::id))), "
                "left_join<U>(on(c(&U::id) == &T::a)), order_by(&T::id));",
                "auto rows = storage.select(union_all(select(as_optional(&U::x), left_join<U>(on(c(&U::id) == "
                "&T::a))), select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,yy", "NULL,3", "NULL,yy", "0,NULL", "NULL,3,NULL,3"});
}

// A star over the right side of a LEFT JOIN, or over a CTE reading a NOT NULL column of it, read a
// row with no match back as 0 and "" through the fields of the struct (card 715). Expected rows
// checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a star over the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT u.* FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT z.*, t.id FROM t LEFT JOIN u AS z ON z.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id) SELECT * FROM c;"),
        lastOf("WITH c AS (SELECT t.id, u.y FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id) SELECT c.* FROM c;"),
        lastOf("WITH c AS (SELECT u.* FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id), d AS (SELECT * FROM c) "
               "SELECT * FROM d;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL|NULL|NULL,7|3|yy",
                                                                      "NULL|NULL|NULL|1,7|3|yy|2",
                                                                      "NULL,yy",
                                                                      "1|NULL,2|yy",
                                                                      "NULL|NULL|NULL,7|3|yy"});
}

// A NOT NULL column of a CTE on the right side of a LEFT JOIN read a row with no match back as 0 and
// "" through the field it is typed by (card 731). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL column of a CTE on the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT x FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT t.id, c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c(i, v) AS (SELECT id, y FROM u) SELECT c.v FROM t LEFT JOIN c ON c.i = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a UNION ALL SELECT x "
               "FROM u;"),
        lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.x FROM t LEFT JOIN d ON d.id = "
               "t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.* FROM t LEFT JOIN d ON d.id = "
               "t.a ORDER BY t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,3",
                                                                      "NULL,3",
                                                                      "NULL|NULL,7|3",
                                                                      "1|NULL|NULL,2|7|3",
                                                                      "NULL,yy",
                                                                      "NULL,3,3",
                                                                      "NULL,3",
                                                                      "NULL|NULL,7|3"});
}

// A compound arm over a CTE beside an arm over the CTE on the right side of a LEFT JOIN read the NULL
// of the second back as 0 or "" (card 739). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a compound arm over a CTE beside an arm over the CTE on the right side of a LEFT JOIN reads "
          "the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a UNION ALL SELECT x FROM "
               "c;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT x FROM c UNION ALL SELECT c.x FROM t LEFT JOIN c ON c.id = "
               "t.a;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a UNION ALL SELECT * FROM "
               "c;"),
        lastOf("WITH c AS (SELECT id, y FROM u) SELECT z.y FROM t LEFT JOIN c AS z ON z.id = t.a UNION ALL SELECT "
               "q.y FROM c AS q;"),
        lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a UNION ALL "
               "SELECT x1 FROM c;"),
        lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT id, x FROM c) SELECT d.x FROM t LEFT JOIN d ON d.id = "
               "t.a UNION ALL SELECT x FROM d;"),
    };
    REQUIRE(
        leftJoinRowValues(statements) ==
        std::vector<std::string>{"NULL,3,3", "3,NULL,3", "NULL|NULL,7|3,7|3", "NULL,yy,yy", "NULL,4,4", "NULL,3,3"});
}

// A NOT NULL column of a CTE whose driving SELECT is a star read a row with no match of a LEFT JOIN
// back as 0 and "" through the field the star reads (card 740). Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL column of a CTE over a star on the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT * FROM u) SELECT c.x FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT * FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT u.* FROM u) SELECT t.id, c.y FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT * FROM u) SELECT * FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,3",
                                                                      "NULL|NULL|NULL,7|3|yy",
                                                                      "1|NULL,2|yy",
                                                                      "1|NULL|NULL|NULL|NULL|NULL,2|7|xyz|7|3|yy"});
}

// A star in the body of a CTE with a column list mapped no column to the names of the list and did
// not compile (card 748). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a star in the body of a CTE with a column list reads the columns the list names") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c(p, q, r) AS (SELECT * FROM u) SELECT c.q, c.r FROM t LEFT JOIN c ON c.p = t.a ORDER BY t.id;"),
        lastOf("WITH c(p, q, r) AS (SELECT u.* FROM u) SELECT c.* FROM t LEFT JOIN c ON c.p = t.a ORDER BY t.id;"),
        lastOf("WITH c(p, q, r, k, l, m) AS (SELECT * FROM u JOIN t ON t.a = u.id) SELECT c.q, c.m FROM t LEFT JOIN c "
               "ON c.p = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT * FROM u), d(p, q, r) AS (SELECT * FROM c) SELECT d.q FROM t LEFT JOIN d ON d.p = "
               "t.a ORDER BY t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL|NULL,3|yy", "NULL|NULL|NULL,7|3|yy", "NULL|NULL,3|xyz", "NULL,3"});
}

// A column the driving SELECT of a CTE computes read a row with no match of a LEFT JOIN back as 0,
// "", false or an empty blob through the type its expression is generated as (card 738). Expected rows checked
// against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: an expression column of a CTE on the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf(
            "WITH c AS (SELECT id, upper(y) AS uy FROM u) SELECT uy FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c(i, v) AS (SELECT id, x > 1 FROM u) SELECT c.v FROM t LEFT JOIN c ON c.i = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 AS x1 FROM u), d AS (SELECT id, x1 FROM c) SELECT d.x1 FROM t LEFT JOIN d "
               "ON d.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, zeroblob(2) AS bb FROM u) SELECT c.bb FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
               "t.id;"),
        lastOf("WITH c AS (SELECT id, cast(x AS BLOB) AS bb FROM u) SELECT c.bb FROM t LEFT JOIN c ON c.id = t.a "
               "ORDER BY t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,4", "NULL,YY", "NULL,1", "NULL,4", "NULL,x'0000'", "NULL,x'33'"});
}

// A NOT NULL column of a CTE repeating a column name — `t.id` and `c.id`, which SQLite names `id` and
// `id:1` — read a row with no match of the LEFT JOIN in its body back as 0 and "" through a star over
// it (card 742). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL column of a CTE repeating a column name beside a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x, y FROM u), d AS (SELECT t.id, t.a, t.b, c.id, c.x, c.y FROM t LEFT JOIN c ON "
               "c.id = t.a) SELECT * FROM d ORDER BY id;"),
        lastOf("WITH c AS (SELECT id, x, y FROM u), d AS (SELECT t.*, c.* FROM t LEFT JOIN c ON c.id = t.a) SELECT * "
               "FROM d ORDER BY id;"),
        lastOf("WITH c AS (SELECT id, x, y FROM u), d AS (SELECT * FROM t LEFT JOIN c ON c.id = t.a) SELECT * FROM d "
               "ORDER BY id;"),
        lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT t.id, c.id, c.x FROM t LEFT JOIN c ON c.id = t.a) SELECT "
               "\"id:1\" FROM d ORDER BY id;"),
        lastOf("WITH d AS (SELECT t.id, u.id, u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d ORDER BY id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1|NULL|NULL|NULL|NULL|NULL,2|7|xyz|7|3|yy",
                                                                      "1|NULL|NULL|NULL|NULL|NULL,2|7|xyz|7|3|yy",
                                                                      "1|NULL|NULL|NULL|NULL|NULL,2|7|xyz|7|3|yy",
                                                                      "NULL,7",
                                                                      "1|NULL|NULL,2|7|yy"});
}

// A CTE whose column list repeats a name - built of the names of its columns beside an expression
// named by `AS`, or written so - did not compile; SQLite renames the repeated name `id:1` (card 752).
// Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a CTE whose column list repeats a name reads the columns SQLite renames") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH d AS (SELECT t.id, u.x + 1 AS id FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d ORDER BY id;"),
        lastOf("WITH d AS (SELECT t.id, u.id, 5 AS \"id:1\" FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d ORDER BY "
               "id;"),
        lastOf("WITH d(p, p) AS (SELECT t.id, u.id FROM t LEFT JOIN u ON u.id = t.a) SELECT * FROM d ORDER BY p;"),
        lastOf("WITH d AS (SELECT t.id, u.x + 1 AS id, t.b FROM t LEFT JOIN u ON u.id = t.a) SELECT b, \"id:1\" FROM d "
               "WHERE \"id:1\" IS NOT NULL;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"1|NULL,2|4", "1|NULL|5,2|7|5", "1|NULL,2|7", "xyz|4"});
}

// A column the driving SELECT of a CTE computes over a LEFT JOIN of its own, and a COALESCE column
// of a CTE on the right side of one, read a row with no match back as 0 or "" (card 750). Expected
// rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: an expression column of a CTE over a LEFT JOIN of its own reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT t.id, u.x + 1 AS x1 FROM t LEFT JOIN u ON u.id = t.a) SELECT c.x1 FROM c ORDER BY "
               "c.id;"),
        lastOf("WITH c AS (SELECT t.id, upper(u.y) AS y1 FROM t LEFT JOIN u ON u.id = t.a) SELECT c.y1 FROM c ORDER "
               "BY c.id;"),
        lastOf("WITH c(i, v) AS (SELECT t.id, u.y || 'z' FROM t LEFT JOIN u ON u.id = t.a) SELECT v FROM c ORDER BY "
               "i;"),
        lastOf("WITH c AS (SELECT t.id, u.x + 1 AS x1 FROM t LEFT JOIN u ON u.id = t.a), d AS (SELECT id, x1 FROM c) "
               "SELECT d.x1 FROM d ORDER BY d.id;"),
        lastOf("WITH c AS (SELECT t.id, coalesce(u.x, 0) AS x1 FROM t LEFT JOIN u ON u.id = t.a) SELECT c.x1 FROM c "
               "ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT id, coalesce(x, 0) AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a ORDER "
               "BY t.id;"),
        lastOf("WITH c AS (SELECT id, ifnull(x, 2) AS x1 FROM u) SELECT c.x1 FROM t LEFT JOIN c ON c.id = t.a ORDER BY "
               "t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,4", "NULL,YY", "NULL,yyz", "NULL,4", "0,3", "NULL,3", "NULL,3"});
}

// An AND or an OR column of a CTE over a LEFT JOIN of its own or over a nullable column read the NULL
// back as false (card 760). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: an AND or an OR column of a CTE over a LEFT JOIN of its own reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT t.id, u.x > 1 AND t.id > 0 AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT c.w FROM "
               "c ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT t.id, u.x > 1 OR t.id < 0 AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT c.w FROM c "
               "ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT t.id, u.x IS NULL OR t.id < 0 AS w FROM t LEFT JOIN u ON u.id = t.a) SELECT c.w "
               "FROM c ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT id, a > 1 AND id > 0 AS v FROM t) SELECT v FROM c ORDER BY id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1", "NULL,1", "1,0", "NULL,1"});
}

// A CTE with an expression column of no alias, read through a star over a LEFT JOIN bringing it in or
// over one of its own, read a row with no match back as `NULL, 0`, and by the name of that column - in
// any clause, a subquery or a later CTE body - did not compile (card 761). Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a CTE read through a star or by the name of an expression column with no alias reads the NULL "
          "back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT * FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf(
            "WITH c AS (SELECT id, x + 1 FROM u) SELECT c.\"x + 1\" FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, upper(y) FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT t.id, u.y || 'z' FROM t LEFT JOIN u ON u.id = t.a) SELECT c.* FROM c ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT c.id FROM t LEFT JOIN c ON c.id = t.a ORDER BY c.\"x + 1\", "
               "t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT t.id FROM t LEFT JOIN c ON c.id = t.a WHERE c.\"x + 1\" IS "
               "NULL ORDER BY t.id;"),
        // Only the row with a match: a scalar subquery over a CTE finding no row reads its NULL back as 0
        // whatever the column, a matter of its own.
        lastOf("WITH c AS (SELECT id, x + 1 FROM u) SELECT t.id, (SELECT c.\"x + 1\" FROM c WHERE c.id = t.a) FROM t "
               "WHERE t.a IS NOT NULL ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT id, \"x + 1\" FROM c) SELECT d.* FROM t LEFT JOIN d "
               "ON d.id = t.a ORDER BY t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL|NULL,7|4",
                                                                      "1|NULL|NULL|NULL|NULL,2|7|xyz|7|4",
                                                                      "NULL,4",
                                                                      "NULL|NULL,7|YY",
                                                                      "1|NULL,2|yyz",
                                                                      "NULL,7",
                                                                      "1",
                                                                      "2|4",
                                                                      "NULL|NULL,7|4"});
}

// The same column read by name in a DML statement under WITH did not compile (card 768). Expected `orders`
// after each statement checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a CTE read by the name of an expression column with no alias in a DML statement changes "
          "SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string orders = lastOf("SELECT oid, uid, name, amount FROM orders ORDER BY oid;");
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT oid, amount + 1 FROM orders) UPDATE orders SET amount = "
                                         "(SELECT c.\"amount + 1\" FROM c WHERE c.oid = orders.oid) WHERE oid = 11;") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5,11|2|b|8,12|1|a|9"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id, id + 10 FROM users) DELETE FROM orders WHERE oid IN "
                                         "(SELECT \"id + 10\" FROM c);") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id, name, id + 10 FROM users) INSERT INTO orders (uid, "
                                         "name, amount) SELECT id, name, \"id + 10\" FROM c WHERE id = 3;") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5,11|2|b|7,12|1|a|9,13|3|c|13"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id, id + 10 FROM users) INSERT INTO orders (uid, name, "
                                         "amount) VALUES (3, 'z', (SELECT c.\"id + 10\" FROM c WHERE c.id = 2));") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5,11|2|b|7,12|1|a|9,13|3|z|12"});
}

// A CTE repeating the text of an expression column with no alias, `x + 1, x + 1`, read through a star
// over a LEFT JOIN bringing it in read a row with no match back as `NULL, 0, 0` (card 765). Expected rows
// checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a CTE repeating the text of an expression column with no alias reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x + 1, x + 1 FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1, X + 1 FROM u) SELECT * FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1, x + 1 FROM u) SELECT c.\"x + 1:1\" FROM t LEFT JOIN c ON c.id = t.a ORDER "
               "BY t.id;"),
        lastOf("WITH c AS (SELECT id, id, upper(y) FROM u) SELECT c.* FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL|NULL|NULL,7|4|4",
                                                                      "1|NULL|NULL|NULL|NULL|NULL,2|7|xyz|7|4|4",
                                                                      "NULL,4",
                                                                      "NULL|NULL|NULL,7|7|YY"});
}

// A CTE reading an earlier one through a star, `d AS (SELECT * FROM c)`, did not compile once a select
// named a column of it, whatever `c` read (card 764). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a star over an earlier CTE in a CTE body reads the rows SQLite does") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c) SELECT d.* FROM t LEFT JOIN d ON d.id = "
               "t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT c.* FROM c) SELECT d.\"x + 1\" FROM t LEFT JOIN d "
               "ON d.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c WHERE id > 0) SELECT * FROM t LEFT JOIN d "
               "ON d.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x + 1 FROM u), d AS (SELECT * FROM c), e AS (SELECT * FROM d) SELECT e.* FROM t "
               "LEFT JOIN e ON e.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u), d AS (SELECT * FROM c) SELECT d.* FROM t LEFT JOIN d ON d.id = t.a "
               "ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT * FROM t), d AS (SELECT * FROM c) SELECT d.a FROM d ORDER BY d.id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL|NULL,7|4",
                                                                      "NULL,4",
                                                                      "1|NULL|NULL|NULL|NULL,2|7|xyz|7|4",
                                                                      "NULL|NULL,7|4",
                                                                      "NULL|NULL,7|3",
                                                                      "NULL,7"});
}

// A column the driving SELECT of a CTE computes over a column the schema leaves nullable read a NULL
// of that column back as 0 or "" (card 754). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: an expression column of a CTE over a nullable column reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, a > 1 AS v FROM t) SELECT v FROM c ORDER BY id;"),
        lastOf("WITH c AS (SELECT id, a + 1 AS v FROM t) SELECT v FROM c ORDER BY id;"),
        lastOf("WITH c(i, v) AS (SELECT id, b || 'x' FROM t) SELECT v FROM c ORDER BY i;"),
        lastOf("WITH c AS (SELECT id, upper(b) AS v FROM t) SELECT c.v FROM c ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT id, a + 1 AS x FROM t), d AS (SELECT id, x * 2 AS w FROM c) SELECT w FROM d ORDER "
               "BY id;"),
        lastOf("WITH c AS (SELECT id, id + 1 AS v FROM t) SELECT v FROM c ORDER BY id;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,1", "NULL,8", "NULL,xyzx", "NULL,XYZ", "NULL,16", "2,3"});
}

// A literal or a CASE column of a CTE, and the literal column of a recursive CTE, read a row with no
// match of a LEFT JOIN back as 0 or "" (card 751). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a literal or a CASE column of a CTE on the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, 1 AS one FROM u) SELECT c.one FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, 'q' AS s FROM u) SELECT c.s FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, CASE WHEN x > 1 THEN 'a' ELSE 'b' END AS k FROM u) SELECT c.k FROM t LEFT JOIN "
               "c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH RECURSIVE c(id, n) AS (SELECT 7, 1 UNION ALL SELECT id + 1, n + 1 FROM c WHERE n < 2) SELECT c.n "
               "FROM t LEFT JOIN c ON c.id = t.a ORDER BY t.id;"),
        lastOf("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM c WHERE n < 3) SELECT n FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1", "NULL,q", "NULL,a", "NULL,1", "1,2,3"});
}

// A NOT NULL column of a compound CTE read the NULL a later arm reads into it back as 0 or "" through
// the field of the first arm (card 743). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL column of a compound CTE reads back the NULL a later arm reads into it") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT c.id, c.x, t.id, t.a, t.b FROM c "
               "JOIN t ON t.id = c.id ORDER BY c.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT x FROM c ORDER BY id;"),
        lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT * FROM c ORDER BY id;"),
        lastOf("WITH c(i, v) AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM t) SELECT v FROM c ORDER BY i;"),
        lastOf("WITH c AS (SELECT y FROM u UNION ALL SELECT b FROM t) SELECT y FROM c;"),
        lastOf("WITH d AS (SELECT id, a FROM t), c AS (SELECT id, x FROM u UNION ALL SELECT id, a FROM d) SELECT x "
               "FROM c ORDER BY id;"),
        lastOf("WITH c AS (SELECT x FROM u UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a) SELECT x FROM c;"),
        lastOf("WITH c AS (SELECT x FROM u UNION ALL SELECT id FROM t) SELECT x FROM c;"),
        lastOf("WITH d AS (SELECT id, a FROM t), c AS (SELECT x FROM u UNION ALL SELECT a FROM d JOIN u ON u.id = 7) "
               "SELECT x FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1|NULL|1|NULL|NULL,2|7|2|7|xyz",
                                                                      "NULL,7,3",
                                                                      "1|NULL,2|7,7|3",
                                                                      "NULL,7,3",
                                                                      "yy,NULL,xyz",
                                                                      "NULL,7,3",
                                                                      "3,NULL,3",
                                                                      "3,1,2",
                                                                      "3,NULL,7"});
}

// A column of a compound CTE an arm computes a NULL into read it back as 0 or false through the plain
// type of the expression (card 709). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a column of a compound CTE reads back the NULL an arm computes into it") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT a + 1 AS v FROM t UNION ALL SELECT x FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT id, a > 1 AS v FROM t UNION ALL SELECT id, 1 FROM u) SELECT id, v FROM c;"),
        lastOf("WITH c AS (SELECT x AS v FROM u UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT x AS v FROM u UNION ALL SELECT 1 / 0) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT x AS v FROM u UNION ALL SELECT a IS NULL FROM t) SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1,1,1",
                                                                      "NULL,1,NULL,1",
                                                                      "NULL,8,3",
                                                                      "1|NULL,2|1,7|1",
                                                                      "3,NULL,1",
                                                                      "3,NULL",
                                                                      "3,1,0"});
}

// A CASE with no ELSE, or with a NULL branch, read the NULL it answers where it takes no branch back
// as 0 or "" in an arm of a compound and in a CTE (card 756). Expected rows checked against sqlite3
// 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a CASE that answers NULL in a compound arm or a CTE reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT CASE WHEN a > 1 THEN 1 END FROM t UNION ALL SELECT x FROM u;"),
        lastOf("SELECT x FROM u UNION ALL SELECT CASE WHEN a > 1 THEN 1 END FROM t;"),
        lastOf("SELECT CASE WHEN a > 1 THEN 1 ELSE NULL END FROM t UNION ALL SELECT x FROM u;"),
        lastOf("SELECT CASE WHEN a > 1 THEN 'q' END FROM t UNION ALL SELECT y FROM u;"),
        lastOf("SELECT CASE WHEN a > 1 THEN 1 END, b FROM t UNION ALL SELECT x, y FROM u;"),
        lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 1 END AS v FROM t UNION ALL SELECT x FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT CASE WHEN a > 1 THEN 2 END FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT id, CASE WHEN a > 1 THEN 1 END AS v FROM t) SELECT v FROM c ORDER BY id;"),
        lastOf("WITH c AS (SELECT id, CASE WHEN a > 1 THEN 'q' END AS v FROM t) SELECT v FROM c ORDER BY id;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1,3",
                                                                      "3,NULL,1",
                                                                      "NULL,1,3",
                                                                      "NULL,q,yy",
                                                                      "NULL|NULL,1|xyz,3|yy",
                                                                      "NULL,1,3",
                                                                      "1,NULL,2",
                                                                      "NULL,1",
                                                                      "NULL,q"});
}

// A column of a compound CTE a NULL arm reads into read the NULL back as "" or 0 through the type of
// the first arm (card 736). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a column of a compound CTE reads back the NULL a NULL arm gives it") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT NULL) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT NULL) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS p, 'q' AS v UNION ALL SELECT NULL, NULL) SELECT p, v FROM c;"),
        lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT b FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT y FROM u UNION ALL SELECT NULL FROM t) SELECT y FROM c;"),
        lastOf("WITH c AS (SELECT id, x FROM u UNION ALL SELECT id, NULL FROM t) SELECT id, x FROM c;"),
        lastOf("WITH c AS (SELECT y FROM u UNION ALL SELECT NULL), d AS (SELECT y FROM c) SELECT y FROM d;"),
        lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT 'r') SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"q,NULL",
                                                                      "1,NULL",
                                                                      "1|q,NULL|NULL",
                                                                      "q,NULL,xyz",
                                                                      "yy,NULL,NULL",
                                                                      "7|3,1|NULL,2|NULL",
                                                                      "yy,NULL",
                                                                      "q,r"});
}

// A column of a compound CTE whose driving arm is a NULL read every row back as `nullptr`, the type of
// that arm (card 757). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a column of a compound CTE reads back the rows of the arms after a NULL driving arm") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT 'q') SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT NULL UNION ALL SELECT y FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT b FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS p, NULL AS v UNION ALL SELECT 2, 'q') SELECT p, v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT rowid FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x FROM u UNION ALL SELECT 2.5) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT a > 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT NULL UNION ALL SELECT 'q') SELECT v FROM c;"),
        lastOf("WITH RECURSIVE c(n) AS (SELECT NULL UNION ALL SELECT 1 FROM c WHERE n IS NULL) SELECT n FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,q",
                                                                      "NULL,yy",
                                                                      "NULL,NULL,xyz",
                                                                      "1|NULL,2|q",
                                                                      "NULL,3",
                                                                      "NULL,7",
                                                                      "NULL,3,2.5",
                                                                      "NULL,NULL,1",
                                                                      "NULL,NULL,q",
                                                                      "NULL,1"});
}

// A column of a compound CTE whose driving arm is a NULL read every row back as `nullptr` where the arms
// after it were a call sqlite_orm types an `std::unique_ptr`, a COALESCE or a NULLIF, a blob literal or a
// column of an earlier such CTE (card 769). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a column of a compound CTE reads back the values of calls, blobs and earlier CTE columns "
          "after a NULL driving arm") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT max(x) FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT min(y) FROM u) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT sum(a) FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT abs(a) FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT sum(x) FROM u UNION ALL SELECT 2.5) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT nullif(a, 0) FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT coalesce(b, 'd') FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT coalesce(a, 5) FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x'41') SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT 'q'), d AS (SELECT NULL AS w UNION ALL SELECT v FROM c) "
               "SELECT w FROM d;"),
        lastOf("WITH c AS (SELECT NULL AS v UNION ALL SELECT x FROM u), d AS (SELECT NULL AS w UNION ALL SELECT v "
               "FROM c) SELECT w FROM d;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,3",
                                                                      "NULL,yy",
                                                                      "NULL,7",
                                                                      "NULL,NULL,7",
                                                                      "NULL,3,2.5",
                                                                      "NULL,NULL,7",
                                                                      "NULL,d,xyz",
                                                                      "NULL,5,7",
                                                                      "NULL,x'41'",
                                                                      "NULL,NULL,q",
                                                                      "NULL,NULL,3"});
}

// A CTE whose driving SELECT read a `t.*` beside an expression named by `AS` was given no column list, so
// a select reading that expression by its name did not compile (card 770). Expected rows checked against
// sqlite3 over `leftJoinSchema`.
TEST_CASE("runtime: a CTE reading a t.* beside an expression named by AS reads that expression back by name") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT t.*, NULL AS v FROM t UNION ALL SELECT id, a, b, 'q' FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT NULL AS v, t.* FROM t UNION ALL SELECT 'q', id, a, b FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT t.*, NULL AS v, NULL AS w FROM t UNION ALL SELECT id, a, b, 'q', 5 FROM t) "
               "SELECT w FROM c;"),
        lastOf("WITH c AS (SELECT x.*, NULL AS v FROM t AS x UNION ALL SELECT id, a, b, 'q' FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT t.*, NULL AS v FROM t UNION ALL SELECT id, a, b, 'q' FROM t) SELECT v FROM c "
               "WHERE id = 2;"),
        lastOf("WITH c AS (SELECT t.*, a + 1 AS v FROM t) SELECT v FROM c;"),
        lastOf("WITH d AS (SELECT id FROM t), c AS (SELECT d.*, NULL AS v FROM d UNION ALL SELECT 9, 'q') "
               "SELECT v FROM c;"),
        lastOf("WITH t AS (SELECT 5 AS z), c AS (SELECT t.*, NULL AS v FROM t UNION ALL SELECT 6, 'q') "
               "SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,NULL,q,q",
                                                                      "NULL,NULL,q,q",
                                                                      "NULL,NULL,5,5",
                                                                      "NULL,NULL,q,q",
                                                                      "NULL,q",
                                                                      "NULL,8",
                                                                      "NULL,NULL,q",
                                                                      "NULL,q"});
}

// A `t.*` beside an expression named by `AS` whose names repeat reads back the names SQLite gives, `id:1`, not a
// list made from the star (card 770). Expected rows checked against sqlite3 over `leftJoinSchema`.
TEST_CASE("runtime: a CTE reading a t.* beside an expression named by AS reads back the names that repeat") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT t.*, u.*, NULL AS v FROM t JOIN u ON u.id = t.a UNION ALL SELECT 1, 2, 'b', 3, 4, "
               "'y', 'q') SELECT v, y FROM c ORDER BY y;"),
        lastOf("WITH c AS (SELECT t.*, t.*, NULL AS v FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT t.*, a + 1 AS id FROM t UNION ALL SELECT 9, 9, 'z', 10) SELECT id FROM c;"),
    };
    // A NULL no other SELECT gives a type is read back as `nullptr`, the NULL sqlite3 gives.
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"q|y,NULL|yy", "nullptr,nullptr", "1,2,9"});
}

// A column of a compound CTE read an arm of a wider arithmetic type than the driving arm back narrowed,
// through the type of the driving arm: `a > 1 UNION SELECT 2` read the 2 as `true` (card 753). Expected
// rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a column of a compound CTE reads back the values of arms wider than the driving arm") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION SELECT 2 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v FROM t UNION SELECT a + 0.5 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT 2.5) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT a > 1 AS v, id FROM t UNION ALL SELECT 5, id FROM t) SELECT v, id FROM c;"),
        lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT id FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT a & 1 AS v FROM t UNION ALL SELECT 3000000000 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT CASE WHEN a > 1 THEN 1 END AS v FROM t UNION ALL SELECT 2.5 FROM t) "
               "SELECT v FROM c;"),
        lastOf("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 0.5 FROM c WHERE n < 3) SELECT n FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v FROM t UNION ALL SELECT a + 0.5 FROM t) SELECT v / 2 FROM c;"),
        lastOf("WITH c AS (SELECT a > 1 AS v FROM t UNION ALL SELECT 2 FROM t) SELECT count(*) FROM c WHERE v = 2;"),
        // The later arm is an expression: sqlite_orm binds a literal arm, and a bare bound parameter
        // there drops the INTEGER affinity of the CAST in sqlite3 3.45 and later all the same.
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT a + 0.5 FROM t) "
               "SELECT count(*) FROM c WHERE v = '7';"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1,2",
                                                                      "NULL,1,7.5",
                                                                      "1,2.5",
                                                                      "NULL|1,1|2,5|1,5|2",
                                                                      "NULL,1,1,2",
                                                                      "NULL,1,3000000000,3000000000",
                                                                      "NULL,1,2.5,2.5",
                                                                      "1,1.5,2,2.5,3",
                                                                      "0,0,NULL,3.75",
                                                                      "2",
                                                                      "1"});
}

// A column of a compound CTE whose driving arm is a column reference, a CAST or a call sqlite_orm types
// by a reduction of its own read an arm wider than it back narrowed: `id AS v UNION ALL SELECT 2.5` read
// the 2.5 as 2 (card 771). The column keeps the affinity its driving arm gives it: `v = '7'` finds the
// 7. Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a column reference driving a compound CTE reads back the values of wider arms") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT coalesce(a, 1) AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT abs(a) AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT a + 0.5 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT a AS v, id FROM t UNION ALL SELECT 2.5, id FROM t) SELECT v, id FROM c;"),
        lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT * FROM c;"),
        lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT v FROM c UNION ALL SELECT 0.5;"),
        lastOf(
            "WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 2.5 FROM t), d AS (SELECT v FROM c) SELECT v FROM d;"),
        lastOf(
            "WITH RECURSIVE c(n) AS (SELECT id FROM t UNION ALL SELECT n + 0.5 FROM c WHERE n < 2) SELECT n FROM c;"),
        // The later arm is an expression: sqlite_orm binds a literal arm, and a bare bound parameter
        // there drops the affinity of the column in sqlite3 3.45 and later all the same.
        lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT a + 0.5 FROM t) SELECT v FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT a + 0.5 FROM t) "
               "SELECT v FROM c WHERE v = '7';"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1,2,2.5,2.5",
                                                                      "NULL,7,2.5,2.5",
                                                                      "1,7,2.5,2.5",
                                                                      "NULL,7,2.5,2.5",
                                                                      "NULL,7,NULL,7.5",
                                                                      "NULL|1,7|2,2.5|1,2.5|2",
                                                                      "NULL,7,2.5,2.5",
                                                                      "NULL,7,2.5,2.5,0.5",
                                                                      "1,2,2.5,2.5",
                                                                      "1,2,1.5,2",
                                                                      "7",
                                                                      "7"});
}

// A literal arm of a compound CTE whose driving arm is a column reference or a CAST of an arithmetic
// type took the affinity of the column away: sqlite_orm binds the literal, and sqlite3 3.45 and later
// give the column no affinity beside a bare bound parameter, so `v = '7'` found no row (card 772). The
// sqlite3 3.37 of a local build keeps the affinity either way; CI runs 3.45. Expected rows checked
// against sqlite3 3.51 and the generated code against the 3.45.1 amalgamation over `leftJoinSchema`.
TEST_CASE("runtime: a literal arm of a compound CTE keeps the affinity of its driving column") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5) "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION SELECT 3 FROM t UNION SELECT TRUE) "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS REAL) AS v FROM t UNION ALL SELECT -2.5 UNION ALL SELECT 3000000000) "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 2.5) SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 2.5 FROM t) SELECT count(*) FROM c WHERE v = '2';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v, b FROM t UNION ALL SELECT 2.5, 'z') "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH RECURSIVE c(n) AS (SELECT CAST(a AS INTEGER) FROM t UNION ALL SELECT 2.5 FROM c WHERE n < 2) "
               "SELECT count(*) FROM c WHERE n = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5), d AS (SELECT v FROM c) "
               "SELECT count(*) FROM d WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5) SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"1", "1", "1", "1", "1", "1", "1", "1", "NULL,7,2.5"});
}

// The rows of a literal arm of such a CTE are compared with the value of the arm, which has no affinity in
// SQLite: `SELECT 3` matches no `v = '3'`. A CAST of the literal to its own type kept the affinity of the
// column and gave the arm one too, so the literal rows matched; `c(literal) + 0` keeps the column's and
// gives the arm none. A NULL arm is cast to the type of the driving arm, which keeps the affinity and
// matches nothing (card 772). Expected rows checked against sqlite3 3.51, the generated code against the
// 3.45.1 amalgamation over `leftJoinSchema`.
TEST_CASE("runtime: a literal arm of a compound CTE compares with no affinity of its own") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 2.5) "
               "SELECT count(*) FROM c WHERE v = '2.5';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 3) "
               "SELECT count(*) FROM c WHERE v = '3';"),
        lastOf(
            "WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION SELECT 3) SELECT count(*) FROM c WHERE v = '3';"),
        lastOf("WITH c AS (SELECT a AS v FROM t UNION ALL SELECT 3) SELECT count(*) FROM c WHERE v = '3';"),
        lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT 3) SELECT count(*) FROM c WHERE v IN ('3', '7');"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT TRUE) "
               "SELECT count(*) FROM c WHERE v = '1';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t INTERSECT SELECT 7) "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 3), d AS (SELECT v FROM c) "
               "SELECT count(*) FROM d WHERE v = '3';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT NULL) "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS REAL) AS v FROM t UNION ALL SELECT NULL UNION ALL SELECT 3) "
               "SELECT count(*) FROM c WHERE v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v, b AS w FROM t UNION ALL SELECT 3, NULL) "
               "SELECT count(*) FROM c WHERE v = '3' OR v = '7';"),
        lastOf("WITH c AS (SELECT CAST(a AS INTEGER) AS v FROM t UNION ALL SELECT 9223372036854775807) "
               "SELECT v FROM c WHERE v > 8;"),
        lastOf("WITH c AS (SELECT id AS v FROM t UNION ALL SELECT NULL) SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<
                std::string>{"0", "0", "0", "0", "0", "0", "0", "0", "1", "1", "1", "9223372036854775807", "1,2,NULL"});
}

// A string or NULL arm of a compound CTE whose driving arm is a column reference or a CAST of a text type
// took the TEXT affinity of the column away the same way: sqlite3 3.45 and later read the bound parameter
// as a value that may be a number, so `v = 7` found no row (card 778). `c(literal) || ""` holds text and,
// like the literal, has no affinity, so the arm itself still matches no `v = 7`. Expected rows checked
// against sqlite3 3.51 and the generated code against the 3.45.1 amalgamation over `leftJoinSchema`.
TEST_CASE("runtime: a string or NULL arm of a compound CTE keeps the TEXT affinity of its driving column") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf(
            "WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT '7') SELECT count(*) FROM c WHERE v = 7;"),
        lastOf(
            "WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT NULL) SELECT count(*) FROM c WHERE v = 7;"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT NULL UNION ALL SELECT '7') "
               "SELECT count(*) FROM c WHERE v = 7;"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION SELECT '7' FROM t) SELECT count(*) FROM c WHERE v "
               "= 7;"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v, b AS w FROM t UNION ALL SELECT '7', 'q') "
               "SELECT count(*) FROM c WHERE v = 7;"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT '7'), d AS (SELECT v FROM c) "
               "SELECT count(*) FROM d WHERE v = 7;"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT '7') "
               "SELECT count(*) FROM t WHERE 7 IN (SELECT v FROM c);"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t WHERE id > 5 UNION ALL SELECT '7') "
               "SELECT count(*) FROM c WHERE v = 7;"),
        lastOf("WITH c AS (SELECT CAST(a AS TEXT) AS v FROM t UNION ALL SELECT '7') SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"1", "1", "1", "1", "1", "1", "2", "0", "NULL,7,7"});
}

// A literal column of a compound CTE an arm computing a NULL reads into read the NULL back as 0 or ""
// through the type of the first arm (card 759). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a literal column of a compound CTE reads back the NULL an arm computes") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT a + 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT CAST(NULL AS TEXT)) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT upper(b) FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT u.x + 1 FROM t LEFT JOIN u ON u.id = t.a) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT id / 0 FROM t) SELECT v FROM c;"),
        lastOf("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM c WHERE n < 3) SELECT n FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT id + 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT abs(a) FROM t) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT max(x) FROM u WHERE 0) SELECT v FROM c;"),
        lastOf("WITH c AS (SELECT 1 AS v UNION ALL SELECT abs(x) FROM u) SELECT v FROM c;"),
        lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT w + 1 FROM d) SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1,NULL,8",
                                                                      "q,NULL",
                                                                      "q,NULL,XYZ",
                                                                      "1,NULL,4",
                                                                      "1,NULL,NULL",
                                                                      "1,2,3",
                                                                      "1,2,3",
                                                                      "1,NULL,7",
                                                                      "1,NULL",
                                                                      "1,3",
                                                                      "1,NULL"});
}

// A literal column of a compound CTE an arm reads a NULL column of an earlier CTE into read the NULL back
// as 0 or "" (card 762). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a literal column of a compound CTE reads back the NULL of an earlier CTE an arm reads") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT w FROM d) SELECT v FROM c;"),
        lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 'q' AS v UNION ALL SELECT w FROM d) SELECT v FROM c;"),
        lastOf("WITH d AS (SELECT NULL AS w), c AS (SELECT 1 AS v UNION ALL SELECT z.w FROM d z) SELECT v FROM c;"),
        lastOf("WITH d AS (SELECT 2 AS w), c AS (SELECT 1 AS v UNION ALL SELECT w FROM d) SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1,NULL", "q,NULL", "1,NULL", "1,2"});
}

// An unqualified column of a later CTE of a FROM of CTEs alone a NULL arm reads into read the NULL back
// as 0, false or "" (card 758). Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: an unqualified column of a later CTE of the FROM reads back the NULL a NULL arm gives it") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT 'q' AS v), d AS (SELECT 1 AS w UNION ALL SELECT NULL) SELECT v, w FROM c, d;"),
        lastOf("WITH c AS (SELECT 'q' AS v UNION ALL SELECT NULL), d AS (SELECT 1 AS w) SELECT w, v FROM d, c;"),
        lastOf("WITH c AS (SELECT 1 AS v), d AS (SELECT a > 1 AS w FROM t UNION ALL SELECT 1) SELECT v, w FROM c, d;"),
        lastOf("WITH c AS (SELECT 1 AS v), d AS (SELECT y AS w FROM u UNION ALL SELECT NULL) SELECT w FROM c, d;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"q|1,q|NULL", "1|q,1|NULL", "1|NULL,1|1,1|1", "yy,NULL"});
}

// A bare `*` over a CTE joined to a table read the columns of the table alone, `asterisk<Orders>()`, on
// either side of the join (card 726). Expected rows checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a bare star over a CTE joined to a table returns the columns of every source") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, name FROM users) SELECT * FROM c JOIN orders ON orders.uid = c.id ORDER BY "
               "orders.oid;"),
        lastOf("WITH c AS (SELECT id, name FROM users) SELECT * FROM orders JOIN c ON orders.uid = c.id ORDER BY "
               "orders.oid;"),
        lastOf("WITH c AS (SELECT id, tag FROM users), d AS (SELECT * FROM c JOIN orders ON orders.uid = c.id) "
               "SELECT * FROM d ORDER BY oid;"),
        lastOf("WITH c AS (SELECT id FROM users) SELECT * FROM c x JOIN c y ON y.id = x.id + 1;"),
        lastOf("WITH c AS (SELECT id, name FROM users WHERE id > 1) SELECT * FROM orders LEFT JOIN c ON c.id = "
               "orders.uid ORDER BY orders.oid;"),
    };
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{"1|a|10|1|a|5,2|b|11|2|b|7,1|a|12|1|a|9",
                                     "10|1|a|5|1|a,11|2|b|7|2|b,12|1|a|9|1|a",
                                     "1|t1|10|1|a|5,2|t2|11|2|b|7,1|t1|12|1|a|9",
                                     "1|2,2|3",
                                     "10|1|a|5|NULL|NULL,11|2|b|7|2|b,12|1|a|9|NULL|NULL"});
}

// A CTE renaming a column by `AS` joined to a table by that name - `USING (uid)`, `NATURAL` - failed to
// prepare or answered every pair of rows: the SQL sqlite_orm writes named the column by its member
// (card 741), in a subquery or through a later CTE reading it as well. Expected rows checked against
// sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a CTE renaming a column joined to a table by that name returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT c.uid, c.tag, orders.oid FROM c JOIN orders "
               "USING (uid) ORDER BY orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT * FROM orders JOIN c USING (uid) ORDER BY "
               "orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT orders.oid, c.tag FROM orders NATURAL JOIN c "
               "ORDER BY orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT * FROM c NATURAL JOIN orders ORDER BY oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users), d AS (SELECT c.tag, orders.oid FROM c JOIN orders "
               "USING (uid)) SELECT * FROM d ORDER BY oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT users.id FROM users WHERE users.tag IN (SELECT "
               "c.tag FROM c NATURAL JOIN orders WHERE orders.oid = 11) ORDER BY users.id;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT users.id, (SELECT orders.oid FROM c JOIN orders "
               "USING (uid) WHERE c.tag = 't2') FROM users ORDER BY users.id;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users), d AS (SELECT uid, tag FROM c) SELECT d.tag, orders.oid "
               "FROM d JOIN orders USING (uid) ORDER BY orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users), d AS (SELECT uid, tag FROM c) SELECT d.tag, orders.oid "
               "FROM d NATURAL JOIN orders ORDER BY orders.oid;"),
    };
    REQUIRE(usersOrdersRowValues(statements) == std::vector<std::string>{"1|t1|10,2|t2|11,1|t1|12",
                                                                         "10|1|a|5|t1,11|2|b|7|t2,12|1|a|9|t1",
                                                                         "10|t1,11|t2,12|t1",
                                                                         "1|t1|10|a|5,2|t2|11|b|7,1|t1|12|a|9",
                                                                         "t1|10,t2|11,t1|12",
                                                                         "2",
                                                                         "1|11,2|11,3|11",
                                                                         "t1|10,t2|11,t1|12",
                                                                         "t1|10,t2|11,t1|12"});
}

// A NATURAL join of an aliased table under a query reading that table plainly as well named the
// enclosing row as the nearer one and lost the CTE before the join - `SQL logic error` or every row
// of the table (card 773); a NATURAL join of an aliased table the code alone names lost the source
// before it. Expected rows checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a NATURAL join of an aliased table returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT orders.oid FROM orders WHERE EXISTS (SELECT 1 "
               "FROM c NATURAL JOIN orders AS v WHERE v.oid = orders.oid AND c.tag = 't1') ORDER BY orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid FROM c NATURAL JOIN orders AS v WHERE "
               "c.tag = 't1' ORDER BY v.oid;"),
        lastOf("SELECT v.oid FROM users NATURAL JOIN orders AS v WHERE v.amount > 5 ORDER BY v.oid;"),
        lastOf("WITH c AS (SELECT tag AS t FROM users) SELECT orders.oid FROM orders WHERE EXISTS (SELECT 1 FROM c "
               "NATURAL JOIN orders AS v WHERE v.oid = orders.oid AND c.t = 't2') ORDER BY orders.oid;"),
        lastOf("SELECT orders.oid FROM orders WHERE EXISTS (SELECT 1 FROM users NATURAL JOIN orders AS v WHERE v.oid "
               "= orders.oid AND users.tag = 't2') ORDER BY orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT orders.oid, (SELECT count(c.tag) FROM c NATURAL "
               "JOIN orders AS v WHERE v.amount < orders.amount) FROM orders ORDER BY orders.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid FROM c NATURAL JOIN orders AS v ORDER BY "
               "v.oid;"),
    };
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{"10,12", "10,12", "11,12", "10,11,12", "11", "10|0,11|1,12|2", "10,11,12"});
}

// A subquery reading the table plainly under a NATURAL join of it aliased named the joined row as its
// own and found no row (card 780). Expected rows checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a NATURAL join of an aliased table a subquery reads past that table returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid FROM c NATURAL JOIN orders AS v WHERE EXISTS "
               "(SELECT 1 FROM orders WHERE orders.uid = v.uid AND orders.oid <> v.oid) ORDER BY v.oid;"),
        lastOf("SELECT v.oid FROM users NATURAL JOIN orders AS v WHERE NOT EXISTS (SELECT 1 FROM orders WHERE "
               "orders.name = v.name AND orders.amount > v.amount) ORDER BY v.oid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.oid, (SELECT count(*) FROM orders WHERE "
               "orders.uid = v.uid) FROM c NATURAL JOIN orders AS v ORDER BY v.oid;"),
        lastOf("SELECT v.oid FROM users NATURAL JOIN orders AS v WHERE EXISTS (SELECT 1 FROM orders AS q WHERE q.name "
               "= v.name AND q.oid <> v.oid) ORDER BY v.oid;"),
    };
    REQUIRE(usersOrdersRowValues(statements) == std::vector<std::string>{"10,12", "11,12", "10|2,11|1,12|2", "10,12"});
}

// A `count(*)` over a CTE joined to an aliased table counted that table and ran over a FROM with no CTE
// in it, `SQL logic error` (card 780). Expected rows checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: count(*) over a CTE joined to an aliased table returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT count(*) FROM c NATURAL JOIN orders AS v WHERE "
               "EXISTS (SELECT 1 FROM orders WHERE orders.uid = v.uid AND orders.oid <> v.oid);"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT v.uid, count(*) FROM c NATURAL JOIN orders AS v "
               "WHERE EXISTS (SELECT 1 FROM orders WHERE orders.name = v.name AND orders.amount > v.amount) GROUP BY "
               "v.uid ORDER BY v.uid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT count(*) FROM c JOIN orders AS v ON v.uid = "
               "c.uid;"),
        lastOf("WITH c AS (SELECT id AS uid, tag FROM users) SELECT orders.oid, (SELECT count(*) FROM c NATURAL JOIN "
               "orders AS v WHERE v.amount > orders.amount) FROM orders ORDER BY orders.oid;"),
    };
    REQUIRE(usersOrdersRowValues(statements) == std::vector<std::string>{"2", "1|1", "3", "10|2,11|1,12|0"});
}

// The same join in a subquery of a DELETE or an UPDATE under WITH deleted or updated every order
// (card 773). Expected `orders` after each statement checked against sqlite3 over the same rows.
TEST_CASE("runtime: a NATURAL join of an aliased table in a subquery of a DML statement changes SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string orders = lastOf("SELECT oid, uid, name, amount FROM orders ORDER BY oid;");
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id AS uid, tag FROM users) DELETE FROM orders WHERE "
                                         "EXISTS (SELECT 1 FROM c NATURAL JOIN orders AS v WHERE v.amount = "
                                         "orders.amount AND c.tag = 't1');") +
                                  " " + orders}) == std::vector<std::string>{"11|2|b|7"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id AS uid, tag FROM users) UPDATE orders SET amount = "
                                         "amount + 100 WHERE EXISTS (SELECT 1 FROM c NATURAL JOIN orders AS v WHERE "
                                         "v.name = orders.name AND c.tag = 't2');") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5,11|2|b|107,12|1|a|9"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id AS uid, tag FROM users) DELETE FROM orders WHERE "
                                         "orders.uid IN (SELECT v.uid FROM c NATURAL JOIN orders AS v WHERE v.amount "
                                         "> orders.amount);") +
                                  " " + orders}) == std::vector<std::string>{"11|2|b|7,12|1|a|9"});
}

// The same join in a subquery of a DELETE, an UPDATE or an INSERT under WITH (card 741): the CTE without
// its list matched no column, and the DELETE removed every order. Expected `orders` after each statement
// checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a CTE renaming a column joined by that name in a DML statement changes SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string orders = lastOf("SELECT oid, uid, name, amount FROM orders ORDER BY oid;");
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id AS uid, tag FROM users) DELETE FROM orders WHERE "
                                         "orders.oid IN (SELECT orders.oid FROM c NATURAL JOIN orders WHERE c.tag = "
                                         "'t1');") +
                                  " " + orders}) == std::vector<std::string>{"11|2|b|7"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id AS uid, tag FROM users) UPDATE orders SET amount = 0 "
                                         "WHERE orders.oid IN (SELECT orders.oid FROM c JOIN orders USING (uid) WHERE "
                                         "c.tag = 't2');") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5,11|2|b|0,12|1|a|9"});
    REQUIRE(usersOrdersRowValues({lastOf("WITH c AS (SELECT id AS uid, tag FROM users) INSERT INTO orders (uid, name, "
                                         "amount) SELECT c.uid, c.tag, orders.amount + 100 FROM c JOIN orders USING "
                                         "(uid) WHERE orders.oid = 11;") +
                                  " " + orders}) == std::vector<std::string>{"10|1|a|5,11|2|b|7,12|1|a|9,13|2|t2|107"});
}

// A star in an arm of a compound beside the right side of a LEFT JOIN read a row with no match back as
// 0 and "" through the fields of the struct (card 729). Expected rows checked against sqlite3 3.51
// over `leftJoinSchema`.
TEST_CASE("runtime: a star in an arm of a compound reads the NULL of a LEFT JOIN back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT u.* FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.* FROM u;"),
        lastOf("SELECT * FROM u UNION ALL SELECT z.* FROM t LEFT JOIN u AS z ON z.id = t.a;"),
        lastOf("SELECT * FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT t.*, u.* FROM t JOIN u ON u.id = t.a;"),
        lastOf("SELECT u.*, 1 FROM t LEFT JOIN u ON u.id = t.a UNION SELECT *, 2 FROM u;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL|NULL|NULL,7|3|yy,7|3|yy",
                                     "7|3|yy,NULL|NULL|NULL,7|3|yy",
                                     "1|NULL|NULL|NULL|NULL|NULL,2|7|xyz|7|3|yy,2|7|xyz|7|3|yy",
                                     "NULL|NULL|NULL|1,7|3|yy|1,7|3|yy|2"});
}

// A column of a CTE whose driving SELECT reads a NOT NULL column of the right side of a LEFT JOIN
// is NULL in a row with no match (card 675): `column<cte_0>(&U::y)` is typed by the field and read
// that row back as "", and `as_optional(&U::y)` in the CTE names no column it is read through
// ("Column not found"), so the select reading the CTE widens the column — through a column list,
// an alias and a CTE reading the CTE alike. Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a CTE column over a NOT NULL column of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id) SELECT y FROM c;"),
        lastOf("WITH c(z) AS (SELECT x FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id) SELECT c.z FROM c;"),
        lastOf(
            "WITH c AS (SELECT v.y AS w FROM t LEFT JOIN u AS v ON v.id = t.a ORDER BY t.id) SELECT k.w FROM c AS k;"),
        lastOf("WITH a AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id), b AS (SELECT y FROM a) "
               "SELECT y FROM b;"),
        lastOf("WITH c AS (SELECT u.y FROM u LEFT JOIN t ON t.a = u.id) SELECT y FROM c;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) == &T::a)), "
                "order_by(&T::id))), select(as_optional(column<cte_0>(&U::y))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__z = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"z\").as(select(&U::x >>= c__z, left_join<U>(on(c(&U::id) == "
                "&T::a)), order_by(&T::id))), select(as_optional(column<cte_0>(c__z))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&U::y).as(select(alias_column<alias_a<U>>(&U::y), "
                "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a)), order_by(&T::id))), "
                "select(as_optional(column<cte_0>(&U::y))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "using cte_1 = decltype(2_ctealias);\n"
                "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) "
                "== &T::a)), order_by(&T::id))), cte<cte_1>().as(select(column<cte_0>(&U::y)))), "
                "select(as_optional(column<cte_1>(&U::y))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<T>(on(c(&T::a) == &U::id)))), "
                "select(column<cte_0>(&U::y)));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,yy", "NULL,3", "NULL,yy", "NULL,yy", "yy"});
}

// An expression over such a CTE column is NULL in a row with no match too (card 675): the column is
// typed by the field its driving SELECT reads, so `iif(1, column<cte_0>(&U::y), "q")` was a
// `std::string` reading that row back as "", `coalesce(column<cte_0>(&U::x) > 1, …)` a `bool` reading
// it back as 0, and a scalar subquery over the CTE was not widened either — the same forms over
// `t LEFT JOIN u` itself all were. Nor was a correlated `c.y` read inside a scalar subquery: the
// subquery's scope resolved the qualifier over its own FROM, which names no `c`. Expected rows
// checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: an expression over a CTE column over a NOT NULL column of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    constexpr std::string_view cte = "WITH c AS (SELECT u.x, u.y FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id) ";
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::x, &U::y), "
                               "left_join<U>(on(c(&U::id) == &T::a)), order_by(&T::id))), ";
    const std::vector<std::string> statements{
        lastOf(std::string(cte) + "SELECT iif(1, y, 'q') FROM c;"),
        lastOf(std::string(cte) + "SELECT coalesce(x > 1, x) FROM c;"),
        lastOf(std::string(cte) + "SELECT (SELECT y FROM c LIMIT 1) FROM t;"),
        lastOf(std::string(cte) + "SELECT iif(1, k.y, 'q') FROM c AS k;"),
        lastOf("WITH c(m) AS (SELECT u.x FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id) "
               "SELECT coalesce(m > 1, m) FROM c;"),
        lastOf(std::string(cte) + "SELECT (SELECT c.y FROM u) FROM c;"),
        lastOf(std::string(cte) + "SELECT (SELECT iif(1, c.y, 'q') FROM u) FROM c;"),
        lastOf(std::string(cte) + "SELECT (SELECT coalesce(c.x > 1, c.x) FROM u) FROM c;"),
        lastOf(std::string(cte) + "SELECT (SELECT k.y FROM u) FROM c AS k;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                prefix + "select(as_optional(iif(1, column<cte_0>(&U::y), \"q\"))));",
                prefix + "select(as_optional(coalesce(column<cte_0>(&U::x) > 1, column<cte_0>(&U::x)))));",
                prefix + "select(as_optional(select(column<cte_0>(&U::y), limit(1))), from<T>()));",
                prefix + "select(as_optional(iif(1, column<cte_0>(&U::y), \"q\"))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__m = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"m\").as(select(&U::x >>= c__m, left_join<U>(on(c(&U::id) == "
                "&T::a)), order_by(&T::id))), select(as_optional(coalesce(column<cte_0>(c__m) > 1, "
                "column<cte_0>(c__m)))));",
                prefix + "select(as_optional(select(column<cte_0>(&U::y), from<U>())), from<cte_0>()));",
                prefix + "select(as_optional(select(iif(1, column<cte_0>(&U::y), \"q\"), from<U>())), from<cte_0>()));",
                prefix + "select(as_optional(select(coalesce(column<cte_0>(&U::x) > 1, column<cte_0>(&U::x)), "
                         "from<U>())), from<cte_0>()));",
                prefix + "select(as_optional(select(column<cte_0>(&U::y), from<U>())), from<cte_0>()));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,yy",
                                                                      "NULL,1",
                                                                      "NULL,NULL",
                                                                      "NULL,yy",
                                                                      "NULL,1",
                                                                      "NULL,yy",
                                                                      "NULL,yy",
                                                                      "NULL,1",
                                                                      "NULL,yy"});
}

// Arms reading a NOT NULL field over different FROM clauses, one of them the right side of a LEFT
// JOIN, are widened together (card 669): the second arm read its NULL back as 0 and as "". Expected
// rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL LEFT JOIN column of a compound over other sources reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT u.x FROM u UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;"),
        lastOf("SELECT u.y FROM u UNION SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_all(select(as_optional(&U::x)), "
                              "select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));",
                              "auto rows = storage.select(union_(select(as_optional(&U::y)), "
                              "select(as_optional(&U::y), left_join<U>(on(c(&U::id) == &T::a)))));",
                          });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"3,NULL,3", "NULL,yy"});
}

// A string literal arm beside a NOT NULL column of the right side of a LEFT JOIN, or beside a CTE
// column over one, left the compound unwidened (card 714): both arms read back as `std::string`, the
// NULL as "". Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a NOT NULL LEFT JOIN column beside a string literal arm of a compound reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT u.y FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT 'q';"),
        lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT y FROM c UNION ALL SELECT 'q';"),
        lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT 'q' UNION ALL SELECT y FROM c;"),
        lastOf("WITH c AS (SELECT u.y, u.x FROM t LEFT JOIN u ON u.id = t.a) SELECT y, x FROM c "
               "UNION ALL SELECT 'q', 3;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(as_optional(&U::y), left_join<U>(on(c(&U::id) == "
                "&T::a))), select(as_optional(\"q\"))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) == &T::a)))), "
                "select(union_all(select(as_optional(column<cte_0>(&U::y))), select(as_optional(\"q\")))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) == &T::a)))), "
                "select(union_all(select(as_optional(\"q\")), select(as_optional(column<cte_0>(&U::y))))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::y, &U::x), left_join<U>(on(c(&U::id) "
                "== &T::a)))), select(union_all(select(columns(as_optional(column<cte_0>(&U::y)), "
                "as_optional(column<cte_0>(&U::x)))), select(columns(as_optional(\"q\"), 3)))));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,yy,q", "NULL,yy,q", "q,NULL,yy", "NULL|NULL,yy|3,q|3"});
}

// A NULL arm beside a string arm of a compound read back as "" (card 732): the `nullptr` converted to
// the `std::string` of the other arms. Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a NULL literal arm beside a string arm of a compound reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT 'q' UNION ALL SELECT NULL;"),
        lastOf("SELECT u.y FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT NULL;"),
        lastOf("SELECT NULL UNION SELECT u.y FROM u;"),
        lastOf("SELECT u.y, u.x FROM u UNION ALL SELECT NULL, 5;"),
        lastOf("SELECT t.b FROM t UNION ALL SELECT NULL;"),
        lastOf("WITH c AS (SELECT u.y FROM t LEFT JOIN u ON u.id = t.a) SELECT y FROM c UNION ALL SELECT NULL;"),
        lastOf("SELECT 'p' UNION ALL SELECT NULL UNION ALL SELECT u.y FROM t LEFT JOIN u ON u.id = t.a;"),
    };
    REQUIRE(statements[5] ==
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(&U::y, left_join<U>(on(c(&U::id) == "
            "&T::a)))), select(union_all(select(as_optional(column<cte_0>(&U::y))), select(nullptr))));");
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"q,NULL",
                                                                      "NULL,yy,NULL",
                                                                      "NULL,yy",
                                                                      "yy|3,NULL|5",
                                                                      "NULL,xyz,NULL",
                                                                      "NULL,yy,NULL",
                                                                      "p,NULL,NULL,yy"});
}

// A NULL arm beside arms of numbers did not compile (card 734): the `nullptr` converts to no number.
// It is cast to the `std::optional` of the type of the column now, and where the rows of several
// columns cross, the arms of a value beside it are widened too. Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a NULL literal arm beside arms of numbers reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT 1 UNION ALL SELECT NULL;"),
        lastOf("SELECT 2.5 UNION ALL SELECT NULL;"),
        lastOf("SELECT t.a FROM t UNION ALL SELECT NULL;"),
        lastOf("SELECT u.x FROM u UNION ALL SELECT NULL;"),
        lastOf("SELECT t.a > 1 FROM t UNION ALL SELECT NULL;"),
        lastOf("SELECT NULL UNION ALL SELECT 1;"),
        lastOf("SELECT 1 UNION ALL SELECT 2.5 UNION ALL SELECT NULL;"),
        lastOf("SELECT u.x FROM u UNION ALL SELECT NULL UNION ALL SELECT t.a FROM t;"),
        lastOf("SELECT u.y, u.x FROM u UNION ALL SELECT 'q', NULL;"),
        lastOf("SELECT t.a & 3 FROM t UNION ALL SELECT NULL;"),
        lastOf("SELECT u.rowid FROM u UNION ALL SELECT NULL;"),
        lastOf("SELECT NULL, 1 UNION ALL SELECT 2, NULL;"),
        lastOf("SELECT u.x, 2.5, u.y FROM u UNION ALL SELECT NULL, NULL, NULL;"),
        lastOf("SELECT NULL, NULL UNION ALL SELECT 1, 'q';"),
        lastOf("SELECT 1, NULL, 3 UNION ALL SELECT NULL, 2, NULL UNION ALL SELECT 4, 5, 6;"),
        lastOf("SELECT NULL, 1 UNION ALL SELECT 2.5, NULL UNION ALL SELECT 3, 4.5;"),
        lastOf("SELECT u.rowid, NULL FROM u UNION ALL SELECT NULL, u.x FROM u;"),
        lastOf("SELECT NULL, 3000000000 UNION ALL SELECT 1, NULL;"),
        lastOf("SELECT t.a > 1, NULL FROM t UNION ALL SELECT NULL, 2.5 UNION ALL SELECT 3, 4;"),
        lastOf("SELECT NULL, 1 EXCEPT SELECT 2.5, NULL;"),
        lastOf("SELECT max(x) FROM u UNION ALL SELECT NULL;"),
        lastOf("SELECT NULL UNION ALL SELECT sum(a) FROM t;"),
        lastOf("SELECT max(x), NULL FROM u UNION ALL SELECT NULL, 1;"),
        lastOf("SELECT NULL, 1 UNION ALL SELECT max(x), NULL FROM u UNION ALL SELECT 3, 4.5;"),
        lastOf("SELECT sum(a), NULL FROM t UNION ALL SELECT NULL, 2 UNION ALL SELECT 1, 3.5;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1,NULL",
                                                                      "2.5,NULL",
                                                                      "NULL,7,NULL",
                                                                      "3,NULL",
                                                                      "NULL,1,NULL",
                                                                      "NULL,1",
                                                                      "1,2.5,NULL",
                                                                      "3,NULL,NULL,7",
                                                                      "yy|3,q|NULL",
                                                                      "NULL,3,NULL",
                                                                      "7,NULL",
                                                                      "NULL|1,2|NULL",
                                                                      "3|2.5|yy,NULL|NULL|NULL",
                                                                      "NULL|NULL,1|q",
                                                                      "1|NULL|3,NULL|2|NULL,4|5|6",
                                                                      "NULL|1,2.5|NULL,3|4.5",
                                                                      "7|NULL,NULL|3",
                                                                      "NULL|3000000000,1|NULL",
                                                                      "NULL|NULL,1|NULL,NULL|2.5,3|4",
                                                                      "NULL|1",
                                                                      "3,NULL",
                                                                      "NULL,7",
                                                                      "3|NULL,NULL|1",
                                                                      "NULL|1,3|NULL,3|4.5",
                                                                      "7|NULL,NULL|2,1|3.5"});
}

// A NULL arm beside text did not compile where the NULLs of several columns cross (card 737): the
// rows met at no common `std::tuple`. The NULL arm is cast to `std::optional<std::string>` there now.
// Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a NULL literal arm beside text reads the NULL back where the rows cross") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT 'a', NULL UNION ALL SELECT NULL, 'b';"),
        lastOf("SELECT u.y, NULL FROM u UNION ALL SELECT NULL, u.y FROM u;"),
        lastOf("SELECT NULL, 'p' UNION ALL SELECT 'q', NULL UNION ALL SELECT NULL, NULL;"),
        lastOf("SELECT 'a', NULL UNION SELECT NULL, 'b';"),
        lastOf("SELECT 'a', NULL, 1 UNION ALL SELECT NULL, 'b', NULL;"),
        lastOf("SELECT u.y, NULL FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT NULL, 'b';"),
        lastOf("SELECT t.b, NULL FROM t UNION ALL SELECT NULL, t.b FROM t;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"a|NULL,NULL|b",
                                                                      "yy|NULL,NULL|yy",
                                                                      "NULL|p,q|NULL,NULL|NULL",
                                                                      "NULL|b,a|NULL",
                                                                      "a|NULL|1,NULL|b|NULL",
                                                                      "NULL|NULL,yy|NULL,NULL|b",
                                                                      "NULL|NULL,xyz|NULL,NULL|NULL,NULL|xyz"});
}

// A row id of the right side of a LEFT JOIN is NULL in a row with no match (card 680): `rowid<U>()`
// read it back as 0, in a plain select and in an arm of a compound, and so did a scalar subquery
// over no row and `lag` on the first row. Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a row id of the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT u._rowid_ FROM t LEFT OUTER JOIN u ON u.id = t.a ORDER BY t.id;"),
        lastOf("SELECT u.oid FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT t.rowid FROM t;"),
        lastOf("SELECT (SELECT u.rowid FROM u WHERE u.id = t.a) FROM t ORDER BY t.id;"),
        lastOf("SELECT lag(t.rowid) OVER (ORDER BY t.id) FROM t ORDER BY t.id;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(rowid<U>()), left_join<U>(on(c(&U::id) == &T::a)), "
                "order_by(&T::id));",
                "auto rows = storage.select(as_optional(_rowid_<U>()), left_outer_join<U>(on(c(&U::id) == &T::a)), "
                "order_by(&T::id));",
                "auto rows = storage.select(union_all(select(as_optional(oid<U>()), left_join<U>(on(c(&U::id) == "
                "&T::a))), select(as_optional(rowid<T>()))));",
                "auto rows = storage.select(as_optional(select(rowid<U>(), from<U>(), where(c(&U::id) == &T::a))), "
                "from<T>(), order_by(&T::id));",
                "auto rows = storage.select(as_optional(lag(rowid<T>()).over(order_by(&T::id))), order_by(&T::id));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,7", "NULL,7", "NULL,7,1,2", "NULL,7", "NULL,1"});
}

// A scalar subquery over a CTE with no row for it is NULL as one over a table is (card 766): the
// column of the CTE, `column<cte_0>(&U::x)`, is typed by the NOT NULL field the body reads, which
// the scope of the subquery left unresolved, so the subquery got no `as_optional` and the NULL was
// read back as 0. A column of a nullable field reads it as it is. Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a scalar subquery over a CTE with no row reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "auto rows = storage.with(cte<cte_0>().as(select(columns(";
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT (SELECT c.x FROM c WHERE c.id = t.a) FROM t ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, y FROM u) SELECT (SELECT y FROM c WHERE c.id = t.a) FROM t ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x AS v FROM u) SELECT (SELECT k.v FROM c AS k WHERE k.id = t.a) FROM t "
               "ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT (SELECT c.x FROM c WHERE c.id = t.a) + 1 FROM t "
               "ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, b FROM t) SELECT (SELECT c.b FROM c WHERE c.id = t.a) FROM t ORDER BY t.id;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                prefix + "&U::id, &U::x))), select(as_optional(select(column<cte_0>(&U::x), from<cte_0>(), "
                         "where(column<cte_0>(&U::id) == &T::a))), from<T>(), order_by(&T::id)));",
                prefix + "&U::id, &U::y))), select(as_optional(select(column<cte_0>(&U::y), from<cte_0>(), "
                         "where(column<cte_0>(&U::id) == &T::a))), from<T>(), order_by(&T::id)));",
                prefix + "&U::id, &U::x))), select(as_optional(select(column<cte_0>(&U::x), from<cte_0>(), "
                         "where(column<cte_0>(&U::id) == &T::a))), from<T>(), order_by(&T::id)));",
                prefix + "&U::id, &U::x))), select(as_optional(c(select(column<cte_0>(&U::x), from<cte_0>(), "
                         "where(column<cte_0>(&U::id) == &T::a))) + 1), from<T>(), order_by(&T::id)));",
                prefix + "&T::id, &T::b))), select(select(column<cte_0>(&T::b), from<cte_0>(), "
                         "where(column<cte_0>(&T::id) == &T::a)), from<T>(), order_by(&T::id)));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,3", "NULL,yy", "NULL,3", "NULL,4", "NULL,NULL"});
}

// The same subquery over a CTE in the argument of a call and in an arm of a compound reads the NULL
// of no row back as one over a table does (card 766): `iif(...)` asked whether its argument holds
// no NULL, and the widening of the compound named the type of the arm, both over the resolver of
// the subquery, which left the NOT NULL `c.x` unresolved, so the NULL was read back as 0. Expected
// rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a scalar subquery over a CTE with no row reads the NULL back in a call and a compound") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, &U::x))), select(";
    const std::string subquery =
        "as_optional(select(column<cte_0>(&U::x), from<cte_0>(), where(column<cte_0>(&U::id) == &T::a)))";
    const std::vector<std::string> statements{
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT t.id, iif(t.id > 0, (SELECT c.x FROM c WHERE c.id = t.a), 0) "
               "FROM t ORDER BY t.id;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT t.id, (SELECT c.x FROM c WHERE c.id = t.a) FROM t "
               "UNION ALL SELECT 3, 4;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT 3, 4 "
               "UNION ALL SELECT t.id, (SELECT c.x FROM c WHERE c.id = t.a) FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                prefix + "columns(&T::id, as_optional(iif(c(&T::id) > 0, select(column<cte_0>(&U::x), "
                         "from<cte_0>(), where(column<cte_0>(&U::id) == &T::a)), 0))), from<T>(), "
                         "order_by(&T::id)));",
                prefix + "union_all(select(columns(&T::id, " + subquery + "), from<T>()), select(columns(3, 4)))));",
                prefix + "union_all(select(columns(3, 4)), select(columns(&T::id, " + subquery + "), from<T>()))));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"1|NULL,2|3", "1|NULL,2|3,3|4", "3|4,1|NULL,2|3"});
}

// The same subquery in a three-argument `iif(...)` in an arm of a compound reads the NULL of no row
// back as it does with no compound (card 774): the widening of the compound named no type for the
// `iif(...)` arm, so it left the arm as written, and the NULL was read back as 0, over a table and
// over a CTE, in either arm, and as the empty string beside a string literal. Expected rows checked
// against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a scalar subquery with no row in an iif reads the NULL back in a compound") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "auto rows = storage.with(cte<cte_0>().as(select(columns(&U::id, &U::x))), select(";
    const std::string overTable =
        "as_optional(iif(c(&T::id) > 0, select(&U::x, from<U>(), where(c(&U::id) == &T::a)), 0))";
    const std::string overCte = "as_optional(iif(c(&T::id) > 0, select(column<cte_0>(&U::x), from<cte_0>(), "
                                "where(column<cte_0>(&U::id) == &T::a)), 0))";
    const std::vector<std::string> statements{
        lastOf("SELECT t.id, iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t UNION ALL SELECT 3, 4;"),
        lastOf("SELECT 3, 4 UNION ALL SELECT t.id, iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t;"),
        lastOf("SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t UNION ALL SELECT 4;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT t.id, iif(t.id > 0, (SELECT c.x FROM c WHERE c.id = t.a), 0) "
               "FROM t UNION ALL SELECT 3, 4;"),
        lastOf("WITH c AS (SELECT id, x FROM u) SELECT 3, 4 "
               "UNION ALL SELECT t.id, iif(t.id > 0, (SELECT c.x FROM c WHERE c.id = t.a), 0) FROM t;"),
        lastOf("SELECT t.id, iif(t.id > 0, (SELECT u.y FROM u WHERE u.id = t.a), 'n') FROM t UNION ALL SELECT 3, 'q';"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(columns(&T::id, " + overTable +
                    "), from<T>()), select(columns(3, 4))));",
                "auto rows = storage.select(union_all(select(columns(3, 4)), select(columns(&T::id, " + overTable +
                    "), from<T>())));",
                "auto rows = storage.select(union_all(select(" + overTable + ", from<T>()), select(4)));",
                prefix + "union_all(select(columns(&T::id, " + overCte + "), from<T>()), select(columns(3, 4)))));",
                prefix + "union_all(select(columns(3, 4)), select(columns(&T::id, " + overCte + "), from<T>()))));",
                "auto rows = storage.select(union_all(select(columns(&T::id, as_optional(iif(c(&T::id) > 0, "
                "select(&U::y, from<U>(), where(c(&U::id) == &T::a)), \"n\"))), from<T>()), "
                "select(columns(3, as_optional(\"q\")))));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"1|NULL,2|3,3|4",
                                                                      "3|4,1|NULL,2|3",
                                                                      "NULL,3,4",
                                                                      "1|NULL,2|3,3|4",
                                                                      "3|4,1|NULL,2|3",
                                                                      "1|NULL,2|yy,3|q"});
}

// The `iif(...)` typed by the values it picks between drives the widening of the body of a compound CTE
// too (card 774): an `iif(...)` driving arm is read back through the type of the wider arm, where it read
// 2.5 as 2 before, and an integer literal driving arm beside an `iif(...)` arm with a scalar subquery is
// read back through `ifnull<int64_t>`, the subquery's NULL of no row with it. Expected rows checked
// against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: an iif in the body of a compound CTE reads back the values of either arm") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__v = colalias_a{};\n"
                               "auto rows = storage.with(cte<cte_0>(\"v\").as(union_all(select(";
    const std::vector<std::string> statements{
        lastOf("WITH c(v) AS (SELECT iif(t.id > 1, t.id, 0) FROM t UNION ALL SELECT 2.5) SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT 4 UNION ALL SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) "
               "FROM t) SELECT v FROM c;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                prefix + "ifnull<std::optional<double>>(iif(c(&T::id) > 1, &T::id, 0), nullptr) >>= c__v), "
                         "select(2.5))), select(column<cte_0>(c__v)));",
                prefix + "ifnull<int64_t>(4, nullptr) >>= c__v), select(iif(c(&T::id) > 0, select(&U::x, "
                         "from<U>(), where(c(&U::id) == &T::a)), 0), from<T>()))), "
                         "select(as_optional(column<cte_0>(c__v))));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"0,2,2.5", "4,NULL,3"});
}

// A three-argument `iif(...)` with a scalar subquery as the column of a CTE reads the NULL of no row back
// as a CASE does (card 777): the body typed the column as the common type of the two values, and the
// select reading the CTE left it as it was, so the NULL was read back as 0, and as the empty string
// beside a string literal, with no compound and in the driving arm of one. Expected rows checked against
// sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a scalar subquery with no row in an iif column of a CTE reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n"
                               "constexpr auto c__v = colalias_a{};\n"
                               "auto rows = storage.with(cte<cte_0>(\"v\").as(";
    const std::string iifOverX = "iif(c(&T::id) > 0, select(&U::x, from<U>(), where(c(&U::id) == &T::a)), 0)";
    const std::vector<std::string> statements{
        lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t) SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) FROM t UNION ALL "
               "SELECT 4) SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.y FROM u WHERE u.id = t.a), 'n') FROM t) SELECT v "
               "FROM c;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                prefix + "select(" + iifOverX + " >>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));",
                prefix + "union_all(select(" + iifOverX +
                    " >>= c__v, from<T>()), select(4))), select(as_optional(column<cte_0>(c__v))));",
                prefix + "select(iif(c(&T::id) > 0, select(&U::y, from<U>(), where(c(&U::id) == &T::a)), \"n\") "
                         ">>= c__v, from<T>())), select(as_optional(column<cte_0>(c__v))));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,3", "NULL,3,4", "NULL,yy"});
}

// An operator over a scalar subquery, a CASE or a three-argument iif carries the NULL of the value
// they pick into the column of a CTE (card 784): the body typed the column as the `double` of the
// operator, and the select reading the CTE left it as it was, so a subquery with no row and one over a
// nullable column were read back as 0, and as the empty string under `upper(...)`. Expected rows
// checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a CTE column computed over a picked value reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("WITH c(v) AS (SELECT (SELECT u.x FROM u WHERE u.id = t.a) + 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT CASE WHEN t.id > 0 THEN (SELECT u.x FROM u WHERE u.id = t.a) ELSE 0 END + 1 "
               "FROM t) SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT iif(t.id > 0, (SELECT u.x FROM u WHERE u.id = t.a), 0) + 1 FROM t) SELECT v "
               "FROM c;"),
        lastOf("WITH c(v) AS (SELECT (SELECT t2.a FROM t t2 WHERE t2.id = t.id) + 1 FROM t) SELECT v FROM c;"),
        lastOf("WITH c(v) AS (SELECT upper((SELECT u.y FROM u WHERE u.id = t.a)) FROM t) SELECT v FROM c;"),
    };
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,4", "NULL,4", "NULL,4", "NULL,8", "NULL,YY"});
}

// The row id of an alias is written as the rowid alias of its table, `alias_column<alias_a<U>>(&U::id)`,
// which reads a NULL back as it is (card 680): typed as the `int64_t` of `rowid<U>()`, it got an
// `as_optional` over it, and beside a plain row id in a compound it did not compile. Expected rows
// checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a row id of an alias of the right side of a LEFT JOIN reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT z.rowid FROM t LEFT JOIN u z ON z.id = t.a ORDER BY t.id;"),
        lastOf("SELECT z.rowid FROM u y LEFT JOIN u z ON z.x = y.id;"),
        lastOf("SELECT z.rowid, t.a > 1 FROM t LEFT JOIN u z ON z.id = t.a UNION ALL SELECT t.rowid, 1 FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(alias_column<alias_a<U>>(&U::id), "
                "left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a)), order_by(&T::id));",
                "auto rows = storage.select(alias_column<alias_b<U>>(&U::id), from<alias_a<U>>(), "
                "left_join<alias_b<U>>(on(alias_column<alias_b<U>>(&U::x) == alias_column<alias_a<U>>(&U::id))));",
                "auto rows = storage.select(union_all(select(columns(alias_column<alias_a<U>>(&U::id), "
                "as_optional(c(&T::a) > 1)), left_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a))), "
                "select(columns(rowid<T>(), 1))));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,7", "NULL", "NULL|NULL,7|1,1|1,2|1"});
}

// A row id beside an INTEGER field in a compound is cast to the field's `int64_t`: `rowid<U>()` is a
// `long long` and the field a `long` on Linux, and widened together, or side by side in a row, they
// had no common type, and none of these compiled (card 680). Expected rows checked against sqlite3 3.51 over
// `leftJoinSchema`.
TEST_CASE("runtime: a row id beside an INTEGER column of a compound reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf(
            "SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;"),
        lastOf("SELECT u.rowid FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.x FROM u;"),
        lastOf("SELECT t.rowid FROM t UNION ALL SELECT u.x FROM t LEFT JOIN u ON u.id = t.a;"),
        lastOf("SELECT t.rowid, u.x FROM t LEFT JOIN u ON u.id = t.a UNION ALL SELECT u.x, u.x FROM u;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<U>())), "
                "left_join<U>(on(c(&U::id) == &T::a))), select(as_optional(&U::x), "
                "left_join<U>(on(c(&U::id) == &T::a)))));",
                "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<U>())), "
                "left_join<U>(on(c(&U::id) == &T::a))), select(as_optional(&U::x))));",
                "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(rowid<T>()))), "
                "select(as_optional(&U::x), left_join<U>(on(c(&U::id) == &T::a)))));",
                "auto rows = storage.select(union_all(select(columns(cast<int64_t>(rowid<T>()), as_optional(&U::x)), "
                "left_join<U>(on(c(&U::id) == &T::a))), select(columns(&U::x, as_optional(&U::x)))));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"NULL,7,NULL,3", "NULL,7,3", "1,2,NULL,3", "1|NULL,2|3,3|3"});
}

// Arms of different arithmetic types are read back through the widest of them, the `int` of a
// literal beside a `bool`, and on master were left as written: `a > 1 UNION ALL 1` read the NULL of
// the comparison back as 0, in the first arm and in the second (card 684). The arms of the common
// type are widened, and the NULL of any arm reads back. Expected rows checked against sqlite3 3.51
// over `leftJoinSchema`.
TEST_CASE("runtime: a compound of mixed arithmetic arms reads the NULL of any arm back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT 1 FROM t;"),
        lastOf("SELECT 1 FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT length(b) FROM t UNION ALL SELECT 1 FROM t;"),
        lastOf("SELECT 1 FROM t UNION ALL SELECT length(b) FROM t;"),
        lastOf("SELECT coalesce(a > 1, a < 0) FROM t UNION ALL SELECT 1 FROM t;"),
        lastOf("SELECT 1 FROM t UNION ALL SELECT coalesce(a > 1, a < 0) FROM t;"),
        lastOf("SELECT likely(a > 1) FROM t UNION ALL SELECT 1 FROM t;"),
        lastOf("SELECT 1 FROM t UNION ALL SELECT likely(a > 1) FROM t;"),
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT 2.5 FROM t UNION ALL SELECT length(b) FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(c(&T::a) > 1), select(as_optional(1), from<T>())));",
                "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), select(c(&T::a) > 1)));",
                "auto rows = storage.select(union_all(select(as_optional(length(&T::b))), "
                "select(as_optional(1), from<T>())));",
                "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), "
                "select(as_optional(length(&T::b)))));",
                "auto rows = storage.select(union_all(select(coalesce(c(&T::a) > 1, c(&T::a) < 0)), "
                "select(as_optional(1), from<T>())));",
                "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), "
                "select(coalesce(c(&T::a) > 1, c(&T::a) < 0))));",
                "auto rows = storage.select(union_all(select(likely(c(&T::a) > 1)), "
                "select(as_optional(1), from<T>())));",
                "auto rows = storage.select(union_all(select(as_optional(1), from<T>()), "
                "select(likely(c(&T::a) > 1))));",
                "auto rows = storage.select(union_all(select(c(&T::a) > 1), select(as_optional(2.5), from<T>()), "
                "select(length(&T::b))));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL,1,1,1",
                                                                      "1,1,NULL,1",
                                                                      "NULL,3,1,1",
                                                                      "1,1,NULL,3",
                                                                      "NULL,1,1,1",
                                                                      "1,1,NULL,1",
                                                                      "NULL,1,1,1",
                                                                      "1,1,NULL,1",
                                                                      "NULL,1,2.5,2.5,NULL,3"});
}

// An IS NULL or a count(*) arm left the compound unwidened (card 710): `a IS NULL UNION ALL
// length(b)` read the NULL of `length(b)` back as 0, `count(*) UNION ALL a > 1` that of the
// comparison. Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a compound beside an IS NULL or a count(*) arm reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT a IS NULL FROM t UNION ALL SELECT length(b) FROM t;"),
        lastOf("SELECT a IS NOT NULL FROM t UNION ALL SELECT length(b) FROM t;"),
        lastOf("SELECT count(*) FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT count(*) FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(is_null(&T::a)), select(as_optional(length(&T::b)))));",
                "auto rows = storage.select(union_all(select(is_not_null(&T::a)), "
                "select(as_optional(length(&T::b)))));",
                "auto rows = storage.select(union_all(select(as_optional(count<T>())), select(c(&T::a) > 1)));",
                "auto rows = storage.select(union_all(select(c(&T::a) > 1), select(as_optional(count<T>()))));",
            });
    REQUIRE(leftJoinRowValues(statements) ==
            std::vector<std::string>{"1,0,NULL,3", "0,1,NULL,3", "2,NULL,1", "NULL,1,2"});
}

// A FILTER or a scalar subquery arm left the compound unwidened (card 733): `count(*) FILTER (...)
// UNION ALL a > 1` and `(SELECT count(*) FROM u) UNION ALL a > 1` read the NULL of the comparison
// back as 0. Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a compound beside a FILTER or a scalar subquery arm reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT count(*) FILTER (WHERE a > 1) FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT count(*) FILTER (WHERE a > 1) FROM t;"),
        lastOf("SELECT count(a) FILTER (WHERE a > 1) FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT (SELECT count(*) FROM u) FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT (SELECT count(*) FROM u) FROM t;"),
        lastOf("SELECT (SELECT x FROM u WHERE id = 9) FROM t UNION ALL SELECT a > 1 FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(as_optional(count<T>().filter(where(c(&T::a) > 1)))), "
                "select(c(&T::a) > 1)));",
                "auto rows = storage.select(union_all(select(c(&T::a) > 1), "
                "select(as_optional(count<T>().filter(where(c(&T::a) > 1))))));",
                "auto rows = storage.select(union_all(select(as_optional(count(&T::a).filter(where(c(&T::a) > 1)))), "
                "select(c(&T::a) > 1)));",
                "auto rows = storage.select(union_all(select(as_optional(select(count<U>())), from<T>()), "
                "select(c(&T::a) > 1)));",
                "auto rows = storage.select(union_all(select(c(&T::a) > 1), "
                "select(as_optional(select(count<U>())), from<T>())));",
                "auto rows = storage.select(union_all(select(as_optional(select(&U::x, where(c(&U::id) == 9))), "
                "from<T>()), select(c(&T::a) > 1)));",
            });
    REQUIRE(
        leftJoinRowValues(statements) ==
        std::vector<std::string>{"1,NULL,1", "NULL,1,1", "1,NULL,1", "1,1,NULL,1", "NULL,1,1,1", "NULL,NULL,NULL,1"});
}

// A `std::unique_ptr` arm — `sum(...)`, `max(...)`, a scalar subquery of one — has a common type
// with no other arm, so the compound did not compile (card 747); read through
// `ifnull<std::optional<T>>(expr, nullptr)` it keeps the value and the NULL. Expected rows checked
// against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a compound beside a std::unique_ptr arm reads the value and the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT sum(a) FILTER (WHERE a > 1) FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT (SELECT max(x) FROM u) FROM t UNION ALL SELECT a > 1 FROM t;"),
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT max(a) FROM t;"),
        lastOf("SELECT sum(a) FROM t UNION ALL SELECT a FROM t;"),
        lastOf("SELECT max(a) FROM t UNION ALL SELECT NULL;"),
        lastOf("SELECT max(x) FROM u UNION ALL SELECT rowid FROM t;"),
        lastOf("SELECT max(b) FROM t UNION ALL SELECT b FROM t;"),
        lastOf("SELECT sum(a) FROM t UNION SELECT 2.5 UNION SELECT a > 1 FROM t ORDER BY 1;"),
        lastOf("SELECT max(a), a > 1 FROM t UNION ALL SELECT a > 1, 1 FROM t;"),
        lastOf("SELECT sum(a) FROM t UNION ALL SELECT max(a) FROM t;"),
        lastOf("SELECT max(x) FROM u UNION ALL SELECT sum(a) FROM t;"),
        lastOf("SELECT max(a) FROM t UNION ALL SELECT max(x) FROM u;"),
        lastOf("SELECT sum(a) FROM t UNION ALL SELECT sum(a) FILTER (WHERE a > 7) FROM t;"),
    };
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"7,NULL,1",
                                                                      "3,3,NULL,1",
                                                                      "NULL,1,7",
                                                                      "7,NULL,7",
                                                                      "7,NULL",
                                                                      "3,1,2",
                                                                      "xyz,NULL,xyz",
                                                                      "NULL,1,2.5,7",
                                                                      "7|1,NULL|1,1|1",
                                                                      "7,7",
                                                                      "3,7",
                                                                      "7,3",
                                                                      "7,NULL"});
}

// Arms of several columns are read back as one `std::tuple` row the others convert to, and the
// column widened per arm on the first round of card 684 left none, so `a > 1, a UNION ALL 1, 5`
// stopped compiling. The arm all the rows convert to is widened, and the NULL of the comparison
// reads back. Expected rows checked against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a compound of several columns of mixed arithmetic arms reads the NULL back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 1, 5 FROM t;"),
        lastOf("SELECT a > 1, b FROM t UNION ALL SELECT 1, 'z' FROM t;"),
        lastOf("SELECT id, a > 1 FROM t UNION ALL SELECT 3, 1 FROM t;"),
        lastOf("SELECT a > 1, a > 2 FROM t UNION ALL SELECT 1, 2 FROM t;"),
        lastOf("SELECT 1, a FROM t UNION ALL SELECT a > 1, 5 FROM t;"),
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 0, 5 FROM t UNION ALL SELECT TRUE, a FROM t;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), "
                              "&T::a)), select(columns(1, 5), from<T>())));",
                              "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), "
                              "&T::b)), select(columns(1, \"z\"), from<T>())));",
                              "auto rows = storage.select(union_all(select(columns(&T::id, as_optional(c(&T::a) > "
                              "1))), select(columns(3, 1), from<T>())));",
                              "auto rows = storage.select(union_all(select(columns(c(&T::a) > 1, c(&T::a) > 2)), "
                              "select(columns(as_optional(1), as_optional(2)), from<T>())));",
                              "auto rows = storage.select(union_all(select(columns(as_optional(1), &T::a)), "
                              "select(columns(c(&T::a) > 1, 5))));",
                              "auto rows = storage.select(union_all(select(columns(as_optional(c(&T::a) > 1), "
                              "&T::a)), select(columns(0, 5), from<T>()), select(columns(as_optional(true), "
                              "&T::a))));",
                          });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL|NULL,1|7,1|5,1|5",
                                                                      "NULL|NULL,1|xyz,1|z,1|z",
                                                                      "1|NULL,2|1,3|1,3|1",
                                                                      "NULL|NULL,1|1,1|2,1|2",
                                                                      "1|NULL,1|7,NULL|5,1|5",
                                                                      "NULL|NULL,1|7,0|5,0|5,1|NULL,1|7"});
}

// The row a compound of several columns met at could narrow a column to `bool` (card 711): `a > 1, a
// UNION ALL -1, 5` read -1 back as 1 and the NULL of `a > 1` as 0, and `id, a > 1 UNION ALL a > 1, id`
// did not compile. The narrower arms are cast to the widest type of the column. Expected rows checked
// against sqlite3 3.51 over `leftJoinSchema`.
TEST_CASE("runtime: a compound of several columns cast to a common row reads every value back") {
    const std::string schema(leftJoinSchema);
    const auto lastOf = [&schema](std::string_view sql) {
        return generateLastOfBatch(schema + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT -1, 5 FROM t;"),
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 0x1, 5 FROM t;"),
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 2.5, 5 FROM t;"),
        lastOf("SELECT id, a > 1 FROM t UNION ALL SELECT a > 1, id FROM t;"),
        lastOf("SELECT id > 1, a FROM t UNION ALL SELECT 2, 5 FROM t;"),
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 0x7FFFFFFF, 5 FROM t;"),
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 0x80000000, 5 FROM t;"),
        lastOf("SELECT a > 1, a FROM t UNION ALL SELECT 3000000000, 5 FROM t;"),
        lastOf("SELECT a > 1 FROM t UNION ALL SELECT 3000000000 FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
                "select(columns(as_optional(-1), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
                "select(columns(as_optional(0x1), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<double>(c(&T::a) > 1)), "
                "&T::a)), select(columns(as_optional(2.5), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(columns(&T::id, as_optional(cast<int64_t>(c(&T::a) > "
                "1)))), select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), &T::id))));",
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::id) > 1)), &T::a)), "
                "select(columns(as_optional(2), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<int>(c(&T::a) > 1)), &T::a)), "
                "select(columns(as_optional(0x7FFFFFFF), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
                "&T::a)), select(columns(as_optional(static_cast<int64_t>(0x80000000)), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(columns(as_optional(cast<int64_t>(c(&T::a) > 1)), "
                "&T::a)), select(columns(as_optional(cast<int64_t>(3000000000)), 5), from<T>())));",
                "auto rows = storage.select(union_all(select(c(&T::a) > 1), "
                "select(as_optional(3000000000), from<T>())));",
            });
    REQUIRE(leftJoinRowValues(statements) == std::vector<std::string>{"NULL|NULL,1|7,-1|5,-1|5",
                                                                      "NULL|NULL,1|7,1|5,1|5",
                                                                      "NULL|NULL,1|7,2.5|5,2.5|5",
                                                                      "1|NULL,2|1,NULL|1,1|2",
                                                                      "0|NULL,1|7,2|5,2|5",
                                                                      "NULL|NULL,1|7,2147483647|5,2147483647|5",
                                                                      "NULL|NULL,1|7,2147483648|5,2147483648|5",
                                                                      "NULL|NULL,1|7,3000000000|5,3000000000|5",
                                                                      "NULL,1,3000000000,3000000000"});
}

// The widening rule leaves an operator over a NULL test alone, and it is right to: sqlite3 3.45.1
// answers `NOT (a IS NULL)` with 0 over a NULL row and 1 over `a = 7`, never with a NULL. (The
// arithmetic forms of the same rule are run in
// "runtime: a predicate under an operator keeps the grouping it was written with".)
TEST_CASE("runtime: an operator over a NULL test needs no widening to keep its value") {
    const std::vector<std::string> statements{
        generate("SELECT NOT (a IS NULL);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(not (is_null(&User::a)));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") == std::vector<std::string>{"0"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"1"});
}

// The IS family used to be refused outright, and the calls it is generated as now have to compile
// and answer what SQLite answers. An argument goes into the call as it is generated — `c(0) - 1` is
// one sqlite_orm unwraps, a bare `c(0)` is not — and an IN on the right of an IS is delimited by
// its CAST. Both expected rows checked against sqlite3 3.51 over `users(a INTEGER)` holding NULL
// first and 7 second: an IS answers 0 or 1 over a NULL, never NULL.
TEST_CASE("runtime: an IS answers what SQLite answers") {
    const std::vector<std::string> statements{
        generate("SELECT a IS NULL - 1;"),
        generate("SELECT a IS NOT NULL - 1;"),
        generate("SELECT a IS a - 1;"),
        generate("SELECT 0 IS 0 - 1;"),
        generate("SELECT a IS NOT DISTINCT FROM NULL;"),
        generate("SELECT a IS DISTINCT FROM 7;"),
        generate("SELECT 1 IS (a IN (1, 7));"),
        generate("SELECT NOT a IS 7;"),
        generate("SELECT (a IS 7) = 1;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(is(&User::a, c(nullptr) - 1));",
                              "auto rows = storage.select(is_not(&User::a, c(nullptr) - 1));",
                              "auto rows = storage.select(is(&User::a, c(&User::a) - 1));",
                              "auto rows = storage.select(is(0, c(0) - 1));",
                              "auto rows = storage.select(is_not_distinct_from(&User::a, nullptr));",
                              "auto rows = storage.select(is_distinct_from(&User::a, 7));",
                              "auto rows = storage.select(is(1, cast<int64_t>(in(&User::a, {1, 7}))));",
                              "auto rows = storage.select(not (is(&User::a, 7)));",
                              "auto rows = storage.select(is(&User::a, 7) == 1);",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"1", "0", "1", "0", "1", "1", "0", "1", "0"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"0", "1", "0", "0", "0", "0", "1", "0", "1"});
}

// A TRUE or FALSE on the right of an IS is a truth test in SQLite, and `is(&User::a, true)` compares
// with the 1 it binds: over a = 2 it answered 0 where SQLite answers `a IS TRUE` with 1. The rows
// checked against sqlite3 3.51 are 2 and NULL in an INTEGER column, 'x' and '0.5' in a TEXT one; the
// last two statements are the controls a sign and the left side keep a comparison.
TEST_CASE("runtime: an IS against TRUE or FALSE answers the truth SQLite tests") {
    const std::vector<std::string> statements{
        generate("SELECT a IS TRUE;"),
        generate("SELECT a IS FALSE;"),
        generate("SELECT a IS NOT TRUE;"),
        generate("SELECT a IS NOT FALSE;"),
        generate("SELECT a IS DISTINCT FROM TRUE;"),
        generate("SELECT a IS NOT DISTINCT FROM FALSE;"),
        generate("SELECT a IS (TRUE);"),
        generate("SELECT a IS +TRUE;"),
        generate("SELECT TRUE IS a;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(is(and_(&User::a, true), true));",
                              "auto rows = storage.select(is(and_(&User::a, true), false));",
                              "auto rows = storage.select(is_not(and_(&User::a, true), true));",
                              "auto rows = storage.select(is_not(and_(&User::a, true), false));",
                              "auto rows = storage.select(is_distinct_from(and_(&User::a, true), true));",
                              "auto rows = storage.select(is_not_distinct_from(and_(&User::a, true), false));",
                              "auto rows = storage.select(is(and_(&User::a, true), true));",
                              "auto rows = storage.select(is(&User::a, true));",
                              "auto rows = storage.select(is(true, &User::a));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "2") ==
            std::vector<std::string>{"1", "0", "0", "1", "0", "0", "1", "0", "0"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"0", "0", "1", "1", "1", "0", "0", "0", "0"});
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "\"x\"") ==
            std::vector<std::string>{"0", "1", "1", "0", "1", "1", "0", "0", "0"});
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "\"0.5\"") ==
            std::vector<std::string>{"1", "0", "0", "1", "0", "0", "1", "0", "0"});
}

// sqlite_orm serializes IN, BETWEEN, LIKE, GLOB, MATCH, IS [NOT] NULL and NOT without parentheses,
// and SQLite binds those looser than the operator around them, so `c(1) - is_null(&User::a)` was
// read back as `(1 - a) IS NULL` — one C++ term, another SQL expression, and no complaint from
// either. The CAST the generator now spells out restores the grouping. Both expected rows checked
// against sqlite3 3.51 over `users(a INTEGER)` holding one row, NULL first and 7 second; on master
// the `a = 7` row answers 0, 1, 0, 0, and the arithmetic over a left-hand predicate does not
// compile at all.
TEST_CASE("runtime: a predicate under an operator keeps the grouping it was written with") {
    const std::vector<std::string> statements{
        generate("SELECT 1 - (a IS NULL);"),
        generate("SELECT 1 - (a NOT NULL);"),
        generate("SELECT 1 - (a IN (1,2,3));"),
        generate("SELECT 1 = (a IS NULL);"),
        generate("SELECT (a IS NULL) + 1;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(c(1) - cast<int64_t>(is_null(&User::a)));",
                              "auto rows = storage.select(c(1) - cast<int64_t>(is_not_null(&User::a)));",
                              "auto rows = storage.select(as_optional(c(1) - cast<int64_t>(in(&User::a, {1, 2, 3}))));",
                              "auto rows = storage.select(c(1) == cast<int64_t>(is_null(&User::a)));",
                              "auto rows = storage.select(cast<int64_t>(is_null(&User::a)) + 1);",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"0", "1", "NULL", "1", "2"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"1", "0", "1", "0", "1"});
}

// A CHECK constraint is the slot where the serialized SQL is the whole product: it is stored in the
// schema and SQLite enforces it from then on, with no C++ term left to hold the grouping. The bare
// predicate made the generated table enforce the opposite of what the source said — the stored
// clause read `CHECK (1 - "a" IS NULL)`, that is `(1 - "a") IS NULL`, so it rejected the `a = 7` row
// it should accept and accepted the NULL row it should reject. Checked against sqlite3 3.45.1 and
// 3.51: `CREATE TABLE t(a INTEGER CHECK(1 - (a IS NULL)))` accepts 7 and rejects NULL.
TEST_CASE("runtime: a predicate in a CHECK constraint is enforced the way the source reads") {
    const std::string generatedCode = generate("CREATE TABLE t(a INTEGER CHECK(1 - (a IS NULL)));");
    REQUIRE(generatedCode == "struct T {\n"
                             "    std::optional<int64_t> a;\n"
                             "};\n"
                             "\n"
                             "auto storage = make_storage(\"\",\n"
                             "    make_table(\"t\",\n"
                             "        make_column(\"a\", &T::a, check(c(1) - cast<int64_t>(is_null(&T::a))))));");
    REQUIRE(checkConstraintBehaviour(generatedCode, {"7", "std::nullopt"}) ==
            std::vector<std::string>{
                "7 accepted",
                "std::nullopt rejected",
                "CREATE TABLE \"t\" (\"a\" INTEGER CHECK (1 - CAST (\"a\" IS NULL AS INTEGER)) NULL)",
            });
}

// A dropped COLLATE used to take the `c(…)` wrap of the operand under it with it, and the operand
// then landed in a plain C++ expression: `('a' COLLATE NOCASE) || 'b'` was two `const char*` under
// C++'s own `||`, so `storage.dump` printed `SELECT 1` and the row came back as 1. Values checked
// against sqlite3 3.51, which answers `ab`, 8, 16 and -5 for these four.
TEST_CASE("runtime: an operand under a dropped COLLATE keeps its value") {
    const std::vector<std::string> statements{
        generate("SELECT ('a' COLLATE NOCASE) || 'b';"),
        generate("SELECT (a COLLATE BINARY) + 1;"),
        generate("SELECT 2 * ((a + 1) COLLATE BINARY);"),
        generate("SELECT -(5 COLLATE BINARY);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(c(\"a\") || \"b\");",
                              "auto rows = storage.select(as_optional(c(&User::a) + 1));",
                              "auto rows = storage.select(as_optional(c(2) * (c(&User::a) + 1)));",
                              "auto rows = storage.select((c(0) - c(5)));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"ab", "8", "16", "-5"});
}

// The sqlite_orm node a result column comes out as is the node under a dropped COLLATE, and so is
// the type the row is read back into: without the widening the NULL row came back as 0 and as "",
// where sqlite3 3.51 answers NULL for all three of these. Checked against it over `users(a INTEGER)`
// holding one row, NULL first and 7 second.
TEST_CASE("runtime: a result column under a dropped COLLATE reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT (a + 1) COLLATE BINARY;"),
        generate("SELECT (a || 'x') COLLATE NOCASE;"),
        generate("SELECT (-a) COLLATE BINARY;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(c(&User::a) + 1));",
                              "auto rows = storage.select(as_optional(c(&User::a) || \"x\"));",
                              "auto rows = storage.select(as_optional((c(0) - c(&User::a))));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"8", "7x", "-7"});
}

// `operator!` is the one sqlite_orm operator that keeps the `c(...)` its operand carries instead of
// unwrapping it, and the walker that collects the tables a statement reads stops at such a wrapper.
// A column a NOT is the only mention of was invisible to it: `select(not c(&User::a))` serialized to
// `SELECT NOT "users"."a"` with no FROM clause at all and threw `SQL logic error` before any value
// reached the caller. The column-pointer form names the same column and the walker reads it. A
// second NOT did not even compile — `negated_condition_t` is neither negatable nor an operator
// argument — which the CAST that delimits it fixes. The same wrapper hides a value from the walk
// that binds one, so `select(not c(0))` ran with an empty parameter and answered NULL where SQLite
// answers 1; `0 + x` is the numeric coercion SQLite applies in a boolean context anyway. Values
// checked against sqlite3 3.51 over `users(a INTEGER)` holding one row, NULL first and 7 second.
TEST_CASE("runtime: a NOT returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT NOT a;"),
        generate("SELECT NOT NOT a;"),
        generate("SELECT NOT (a NOT BETWEEN 1 AND 9);"),
        generate("SELECT NOT 0;"),
        generate("SELECT NOT 0.5;"),
        generate("SELECT NOT 'abc';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(not column<User>(&User::a)));",
                              "auto rows = storage.select(as_optional(not cast<int64_t>(not column<User>(&User::a))));",
                              "auto rows = storage.select(as_optional(not cast<int64_t>(!between(&User::a, 1, 9))));",
                              "auto rows = storage.select(not (c(0) + 0));",
                              "auto rows = storage.select(not (c(0) + 0.5));",
                              "auto rows = storage.select(not (c(0) + \"abc\"));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "1", "0", "1"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"0", "1", "1", "1", "0", "1"});
}

// The same column-pointer form has to reach a NOT wherever it stands, and a CHECK constraint is
// where the serialized SQL is the whole product: it goes into the schema and SQLite enforces it
// from then on. What the clause has to read is `CHECK (NOT "a")` — checked against sqlite3 3.51,
// which accepts 0 and NULL for it and rejects 7.
TEST_CASE("runtime: a NOT over a column in a CHECK constraint is enforced the way the source reads") {
    const std::string generatedCode = generate("CREATE TABLE t(a INTEGER CHECK(NOT a));");
    REQUIRE(generatedCode == "struct T {\n"
                             "    std::optional<int64_t> a;\n"
                             "};\n"
                             "\n"
                             "auto storage = make_storage(\"\",\n"
                             "    make_table(\"t\",\n"
                             "        make_column(\"a\", &T::a, check(not column<T>(&T::a)))));");
    REQUIRE(checkConstraintBehaviour(generatedCode, {"0", "7", "std::nullopt"}) ==
            std::vector<std::string>{
                "0 accepted",
                "7 rejected",
                "std::nullopt accepted",
                "CREATE TABLE \"t\" (\"a\" INTEGER CHECK (NOT \"a\") NULL)",
            });
}

// A column that names a SELECT alias is generated as `get<Alias>()`, not as a column pointer, and
// the statement it stands in already names the table through the aliased result column — so it
// keeps the `c(...)` wrapper it always had and still runs. Checked against sqlite3 3.51: the row
// holding a = 0 is the one `WHERE NOT al` returns.
TEST_CASE("runtime: a SELECT alias under a NOT returns the row SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT a AS al FROM user WHERE NOT al;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "struct AlAlias : sqlite_orm::alias_tag {\n"
                              "    static const std::string& get() {\n"
                              "        static const std::string res = \"al\";\n"
                              "        return res;\n"
                              "    }\n"
                              "};\n"
                              "auto rows = storage.select(as<AlAlias>(&User::a), where(not c(get<AlAlias>())));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "0") == std::vector<std::string>{"0"});
}

// sqlite_orm types `&`, `|`, `<<`, `>>` and `~` as `int`, so the int64 SQLite computes reached the
// caller through a 32-bit truncation: `9223372036854775807 & -1` printed -1. The CAST widens the
// C++ type without moving the value — a bitwise result is an INTEGER or a NULL, and a CAST to
// INTEGER keeps both. Expected values checked against sqlite3 3.51 over `users(a INTEGER)` holding
// one row with a = 9223372036854775807: 9223372036854775807 for the four binary operators and
// -9223372036854775808 for `~a`.
TEST_CASE("runtime: a bitwise result column reads the whole int64 back") {
    const std::vector<std::string> statements{
        generate("SELECT a & -1;"),
        generate("SELECT a | 0;"),
        generate("SELECT a << 0;"),
        generate("SELECT a >> 0;"),
        generate("SELECT ~a;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(cast<int64_t>(c(&User::a) & -1)));",
                              "auto rows = storage.select(as_optional(cast<int64_t>(c(&User::a) | 0)));",
                              "auto rows = storage.select(as_optional(cast<int64_t>(c(&User::a) << 0)));",
                              "auto rows = storage.select(as_optional(cast<int64_t>(c(&User::a) >> 0)));",
                              "auto rows = storage.select(as_optional(cast<int64_t>(~c(&User::a))));",
                          });
    REQUIRE(selectedValues(statements, "int64_t", "9223372036854775807") ==
            std::vector<std::string>{"9223372036854775807",
                                     "9223372036854775807",
                                     "9223372036854775807",
                                     "9223372036854775807",
                                     "-9223372036854775808"});
}

// What the arithmetic operators still do, and why the generated column carries a warning instead of
// a CAST of its own: sqlite_orm types `+`, `-`, `*`, `/` and `%` as `double`, which rounds the
// integers past 2^53, and a CAST to INTEGER would truncate the REAL the very same operators answer
// with as soon as an operand is one. sqlite3 3.51 answers the same two rows with the INTEGERs
// 9223372036854775807 and 9223372036854775806, and the third with the REAL 1.8446744073709552e+19.
TEST_CASE("runtime: an arithmetic result column rounds the int64 it reads back") {
    const std::vector<std::string> statements{
        generate("SELECT a + 0;"),
        generate("SELECT a - 1;"),
        generate("SELECT a * 2;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(c(&User::a) + 0));",
                              "auto rows = storage.select(as_optional(c(&User::a) - 1));",
                              "auto rows = storage.select(as_optional(c(&User::a) * 2));",
                          });
    REQUIRE(selectedValues(statements, "int64_t", "9223372036854775807") ==
            std::vector<std::string>{"9.22337e+18", "9.22337e+18", "1.84467e+19"});
}

// Prefix NOT is weaker than every binary operator in SQLite, AND and OR aside, so `NOT a + 1` is
// `NOT (a + 1)` and `NOT a IN (1, 2)` is `NOT (a IN (1, 2))`. The parser used to give NOT a primary
// as its operand, which regrouped all four of these. Expected values checked against sqlite3 3.51
// over `users(a INTEGER)`: the row a = 7 answers 0, 1, 1, 0 and the row a = NULL answers
// NULL, NULL, NULL, 0.
TEST_CASE("runtime: a prefix NOT groups the way SQLite groups it") {
    const std::vector<std::string> statements{
        generate("SELECT NOT a + 1;"),
        generate("SELECT NOT a IN (1, 2);"),
        generate("SELECT NOT a BETWEEN 8 AND 9;"),
        generate("SELECT NOT (a IS NULL) + 1;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(not (c(&User::a) + 1)));",
                              "auto rows = storage.select(as_optional(not (in(&User::a, {1, 2}))));",
                              "auto rows = storage.select(as_optional(not (between(&User::a, 8, 9))));",
                              "auto rows = storage.select(not (cast<int64_t>(is_null(&User::a)) + 1));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"0", "1", "1", "0"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "0"});
}

// C++ spells a logical OR and a concatenation with the same token, `||`, and sqlite_orm picks
// between its `or_condition_t` and its `conc_t` by the operands: `operator||` builds the OR only
// when one of them is a condition. So `SELECT 1 OR 0` spelled `c(1) or 0` ran as `SELECT 1 || 0`
// and printed '10', and `SELECT (a = 7) || 'x'` spelled `c(&User::a) == 7 || "x"` ran as
// `SELECT (a = 7) OR 'x'` and printed 1. `or_()` and `conc()` name the node they build. Expected
// values checked against sqlite3 3.51 over `users(a INTEGER)` holding one row with a = 7.
TEST_CASE("runtime: an OR and a concatenation return the values SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT 1 OR 0;"),
        generate("SELECT 0 OR 0;"),
        generate("SELECT a OR 0;"),
        generate("SELECT NULL OR 0;"),
        generate("SELECT NULL OR 1;"),
        generate("SELECT 'a' OR 0;"),
        generate("SELECT a OR 0 OR 0;"),
        generate("SELECT -(1 OR 0);"),
        generate("SELECT a = 7 OR 0;"),
        generate("SELECT (a = 7) || 'x';"),
        generate("SELECT (1 OR 0) || 'x';"),
        generate("SELECT (a IS NULL) || 'x';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(or_(1, 0));",
                              "auto rows = storage.select(or_(0, 0));",
                              "auto rows = storage.select(as_optional(or_(&User::a, 0)));",
                              "auto rows = storage.select(as_optional(or_(nullptr, 0)));",
                              "auto rows = storage.select(as_optional(or_(nullptr, 1)));",
                              "auto rows = storage.select(or_(\"a\", 0));",
                              "auto rows = storage.select(as_optional(or_(or_(&User::a, 0), 0)));",
                              "auto rows = storage.select((c(0) - (or_(1, 0))));",
                              "auto rows = storage.select(as_optional(c(&User::a) == 7 or 0));",
                              "auto rows = storage.select(as_optional(conc(c(&User::a) == 7, \"x\")));",
                              "auto rows = storage.select(conc(or_(1, 0), \"x\"));",
                              "auto rows = storage.select(cast<int64_t>(is_null(&User::a)) || \"x\");",
                          });
    REQUIRE(selectedValues(statements, "int", "7") ==
            std::vector<std::string>{"1", "0", "1", "NULL", "1", "0", "1", "-1", "1", "1x", "1x", "0x"});
}

// A predicate serializer parenthesizes none of its arguments, and SQLite binds AND and OR looser
// than every predicate, so an AND or an OR standing there bare escapes into the predicate:
// `is_null(or_(1, 0))` runs as `SELECT 1 OR 0 IS NULL`, which is `1 OR (0 IS NULL)` and answers 1
// where `(1 OR 0) IS NULL` answers 0, and `between(1, or_(1, 0), 3)` runs as
// `SELECT 1 BETWEEN 1 OR 0 AND 3`, which SQLite refuses as a syntax error. The `cast<int64_t>`
// wrapper delimits the argument. A bound of a BETWEEN is not run here: `between(A, T, T)` deduces
// one type for both bounds, so an AND or an OR in one of them does not compile whatever it is
// wrapped in — it did not on master either, where the bound was a `conc_t`. Expected values
// checked against sqlite3 3.51 over `users(a INTEGER)` holding one row with a = 7.
TEST_CASE("runtime: an AND or an OR in a predicate argument returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT (1 OR 0) IS NULL;"),
        generate("SELECT (NULL OR 0) IS NULL;"),
        generate("SELECT (a OR 0) IS NOT NULL;"),
        generate("SELECT (1 OR 0) LIKE 'x';"),
        generate("SELECT (a OR 0) NOT LIKE 'x';"),
        generate("SELECT (1 OR 0) GLOB 'x';"),
        generate("SELECT (1 OR 0) IN (0, 1);"),
        generate("SELECT (1 AND 0) IN (0, 1);"),
        generate("SELECT (a OR 0) NOT IN (0, 1);"),
        generate("SELECT (a OR 0) BETWEEN 0 AND 1;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(is_null(cast<int64_t>(or_(1, 0))));",
                              "auto rows = storage.select(is_null(cast<int64_t>(or_(nullptr, 0))));",
                              "auto rows = storage.select(is_not_null(cast<int64_t>(or_(&User::a, 0))));",
                              "auto rows = storage.select(like(cast<int64_t>(or_(1, 0)), \"x\"));",
                              "auto rows = storage.select(as_optional(!like(cast<int64_t>(or_(&User::a, 0)), \"x\")));",
                              "auto rows = storage.select(glob(cast<int64_t>(or_(1, 0)), \"x\"));",
                              "auto rows = storage.select(in(cast<int64_t>(or_(1, 0)), {0, 1}));",
                              "auto rows = storage.select(in(cast<int64_t>(c(1) and 0), {0, 1}));",
                              "auto rows = storage.select(as_optional(not_in(cast<int64_t>(or_(&User::a, 0)), "
                              "{0, 1})));",
                              "auto rows = storage.select(as_optional(between(cast<int64_t>(or_(&User::a, 0)), "
                              "0, 1)));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"0", "1", "1", "0", "1", "0", "1", "1", "0", "1"});
}

// A negation sqlite_orm serializes as a prefix `NOT` — `not x` and every `!pred` — binds looser
// than the predicates as well, so bare in a predicate argument it took the rest of the predicate
// into itself: `is_null(!like(&User::a, "x"))` ran as `SELECT NOT "a" LIKE 'x' IS NULL`, that is
// `NOT ("a" LIKE 'x' IS NULL)`. Expected values checked against sqlite3 3.51 over
// `users(a INTEGER)` holding one row, NULL first and 7 second; without the CAST the NULL row
// answers 0, 0, 0, 1, NULL, NULL and the 7 row 0, 1, 1, 0, 1, 1.
TEST_CASE("runtime: a NOT in a predicate argument returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT NOT (a) NOT BETWEEN 1 AND 1 IS NULL ISNULL;"),
        generate("SELECT (NOT a) IS NULL;"),
        generate("SELECT (a NOT LIKE 'x') IS NULL;"),
        generate("SELECT (a NOT GLOB 'x') IS NOT NULL;"),
        generate("SELECT (a NOT BETWEEN 1 AND 2) IN (2);"),
        generate("SELECT (a NOT LIKE 'x') = 2;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(not (is_null(is_null(cast<int64_t>(!between(&User::a, 1, 1))))));",
                "auto rows = storage.select(is_null(cast<int64_t>(not column<User>(&User::a))));",
                "auto rows = storage.select(is_null(cast<int64_t>(!like(&User::a, \"x\"))));",
                "auto rows = storage.select(is_not_null(cast<int64_t>(!glob(&User::a, \"x\"))));",
                "auto rows = storage.select(as_optional(in(cast<int64_t>(!between(&User::a, 1, 2)), {2})));",
                "auto rows = storage.select(as_optional(cast<int64_t>(!like(&User::a, \"x\")) == 2));",
            });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"1", "1", "1", "0", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"1", "0", "0", "1", "0", "0"});
}

// The same bare argument regroups after the keyword of a LIKE or a GLOB with a predicate too:
// SQLite reads the predicates and `=` left-associatively at one rank, so `like(7, is_null(&User::a))`
// ran as `SELECT 7 LIKE "a" IS NULL`, that is `(7 LIKE "a") IS NULL`, and answered 1 over a NULL
// row where SQLite answers 0 for the source. A bare comparison in the ESCAPE was read as
// `("x" LIKE "x" ESCAPE 'ab') = 'b'` and threw `ESCAPE expression must be a single character`.
// Expected values checked against sqlite3 3.51 over `users(a INTEGER)` holding one row, NULL first
// and 7 second; without the CAST the 7 row answers 0, 0, 0, 0, 0, 0, 1 for the first seven.
TEST_CASE("runtime: a predicate after the keyword of a LIKE or a GLOB returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT 7 LIKE (a IS NULL);"),
        generate("SELECT '1' LIKE (a = 7);"),
        generate("SELECT '0' GLOB (a IS NULL);"),
        generate("SELECT '1' LIKE (a IN (7));"),
        generate("SELECT '1' LIKE (a BETWEEN 1 AND 9);"),
        generate("SELECT '1' LIKE ('x' LIKE 'x');"),
        generate("SELECT ('1' LIKE (NOT a)) IS NULL;"),
        generate("SELECT 'x' LIKE 'x' ESCAPE ('ab' = 'b');"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(like(7, cast<int64_t>(is_null(&User::a))));",
                "auto rows = storage.select(as_optional(like(\"1\", cast<int64_t>(c(&User::a) == 7))));",
                "auto rows = storage.select(glob(\"0\", cast<int64_t>(is_null(&User::a))));",
                "auto rows = storage.select(as_optional(like(\"1\", cast<int64_t>(in(&User::a, {7})))));",
                "auto rows = storage.select(as_optional(like(\"1\", cast<int64_t>(between(&User::a, 1, 9)))));",
                "auto rows = storage.select(like(\"1\", cast<int64_t>(like(\"x\", \"x\"))));",
                "auto rows = storage.select(is_null(like(\"1\", cast<int64_t>(not column<User>(&User::a)))));",
                "auto rows = storage.select(like(\"x\", \"x\", cast<int64_t>(c(\"ab\") == \"b\")));",
            });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"0", "NULL", "0", "NULL", "NULL", "1", "1", "1"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"0", "1", "1", "1", "1", "1", "0", "1"});
}

// The ESCAPE of a LIKE regroups a bare predicate the same way: `like("x", "y", not_in(&User::a, {1, 2}))`
// ran as `SELECT 'x' LIKE 'y' ESCAPE "a" NOT IN (1, 2)`, that is `('x' LIKE 'y' ESCAPE "a") NOT IN
// (1, 2)`. `'1' LIKE '11'` matches only when the ESCAPE is `1`, so it tells the predicate's 0 from
// its 1. Expected values checked against sqlite3 3.51 over `users(a INTEGER)` holding one row, NULL
// first, 7 second and 1 third; without the CAST the 7 row answers 1, 0, 0, 0, 1, 1 and the 1 row
// 1, 0, 0, 1, 0, 1.
TEST_CASE("runtime: a predicate in the ESCAPE of a LIKE returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT 'x' LIKE 'y' ESCAPE (a NOT IN (1, 2));"),
        generate("SELECT 'x' LIKE 'y' ESCAPE (a IN (1, 2));"),
        generate("SELECT 'x' LIKE 'y' ESCAPE (a IS NULL);"),
        generate("SELECT '1' LIKE '11' ESCAPE (a IN (1, 2));"),
        generate("SELECT '1' LIKE '11' ESCAPE (a NOT IN (1, 2));"),
        generate("SELECT '1' LIKE '11' ESCAPE (a NOT NULL);"),
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "auto rows = storage.select(as_optional(like(\"x\", \"y\", cast<int64_t>(not_in(&User::a, {1, 2})))));",
            "auto rows = storage.select(as_optional(like(\"x\", \"y\", cast<int64_t>(in(&User::a, {1, 2})))));",
            "auto rows = storage.select(like(\"x\", \"y\", cast<int64_t>(is_null(&User::a))));",
            "auto rows = storage.select(as_optional(like(\"1\", \"11\", cast<int64_t>(in(&User::a, {1, 2})))));",
            "auto rows = storage.select(as_optional(like(\"1\", \"11\", cast<int64_t>(not_in(&User::a, {1, 2})))));",
            "auto rows = storage.select(like(\"1\", \"11\", cast<int64_t>(is_not_null(&User::a))));",
        });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "0", "NULL", "NULL", "0"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"0", "0", "0", "0", "1", "1"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "1") ==
            std::vector<std::string>{"0", "0", "0", "1", "0", "1"});
}

// sqlite_orm spells `or` and the concatenation with the same `operator||`, and picks between them
// by the operands, so an OR over operands that are no conditions is generated as the `or_(…)` call
// — an `or_condition_t` either way, which sqlite_orm negates. The `conc_t` the operator spelling
// used to build is not negatable, so a NOT over an OR did not compile at all. A NOT over one still
// carries the CAST every `negated_condition_t` needs under a second NOT. Expected values checked
// against sqlite3 3.51 over `users(a INTEGER)` holding one row with a = 7.
TEST_CASE("runtime: a NOT over an OR returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT NOT (a OR 0);"),
        generate("SELECT NOT (0 OR 0);"),
        generate("SELECT NOT (NULL OR 0);"),
        generate("SELECT NOT (NULL OR 1);"),
        generate("SELECT NOT ('a' OR 0);"),
        generate("SELECT NOT (a = 7 OR 0);"),
        generate("SELECT NOT NOT (a OR 0);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(not (or_(&User::a, 0))));",
                              "auto rows = storage.select(not (or_(0, 0)));",
                              "auto rows = storage.select(as_optional(not (or_(nullptr, 0))));",
                              "auto rows = storage.select(as_optional(not (or_(nullptr, 1))));",
                              "auto rows = storage.select(not (or_(\"a\", 0)));",
                              "auto rows = storage.select(as_optional(not (c(&User::a) == 7 or 0)));",
                              "auto rows = storage.select(as_optional(not cast<int64_t>(not (or_(&User::a, 0)))));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"0", "1", "NULL", "0", "1", "0", "1"});
}

// A concatenation under a NOT is delimited with a CAST to REAL, and REAL is the only type that
// reproduces what SQLite answers: a concatenation gives TEXT (or NULL), and SQLite reads the truth
// of a text value through its real value, so `NOT ('0' || '.5')` is 0 where
// `NOT CAST('0' || '.5' AS INTEGER)` is 1. Expected values checked against sqlite3 3.51 and the
// linked libsqlite3 3.45.1 over `users(a TEXT)` holding one row with a = '0'; the two agree on
// every one of 2032 text values for `NOT x` against `NOT CAST(x AS REAL)`.
TEST_CASE("runtime: a NOT over a concatenation returns the value SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT NOT (a || '.5');"),
        generate("SELECT NOT (a || '');"),
        generate("SELECT NOT (a || '1');"),
        generate("SELECT NOT ('abc' || 'd');"),
        generate("SELECT NOT ('1' || '2');"),
        generate("SELECT NOT (NULL || 'x');"),
        generate("SELECT NOT (a || 'e-400');"),
        generate("SELECT NOT ((a IS NULL) || '5');"),
        generate("SELECT NOT NOT (a || '.5');"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(not cast<double>(c(&User::a) || \".5\")));",
                "auto rows = storage.select(as_optional(not cast<double>(c(&User::a) || \"\")));",
                "auto rows = storage.select(as_optional(not cast<double>(c(&User::a) || \"1\")));",
                "auto rows = storage.select(not cast<double>(c(\"abc\") || \"d\"));",
                "auto rows = storage.select(not cast<double>(c(\"1\") || \"2\"));",
                "auto rows = storage.select(as_optional(not cast<double>(c(nullptr) || \"x\")));",
                "auto rows = storage.select(as_optional(not cast<double>(c(&User::a) || \"e-400\")));",
                "auto rows = storage.select(not cast<double>(cast<int64_t>(is_null(&User::a)) || \"5\"));",
                "auto rows = storage.select(as_optional(not cast<int64_t>(not cast<double>(c(&User::a) || "
                "\".5\"))));",
            });
    REQUIRE(selectedValues(statements, "std::string", "\"0\"") ==
            std::vector<std::string>{"0", "1", "0", "1", "0", "NULL", "1", "0", "1"});
}

// sqlite_orm types a BETWEEN, an IN, a LIKE and a GLOB `bool`, a CAST the type the CAST asks for,
// and a call of a built-in function the return type that function declares, so a NULL row reached
// the caller as false / "" / 0 — silently, with the serialized SQL right. `as_optional` keeps the
// SQL and widens the type. Both expected rows checked against sqlite3 3.51 over `users(a INTEGER)`
// holding one row, NULL first and 7 second; on master the NULL row reads back as 0, 0, 0, 0, 0,
// "", 0, "", 0. The `hex` column is the counter-check: SQLite answers `hex(NULL)` with the empty
// text rather than NULL, so it is not widened and reads back empty either way.
TEST_CASE("runtime: a result column typed by a predicate, a CAST or a function call reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT a BETWEEN 1 AND 9;"),
        generate("SELECT a NOT BETWEEN 1 AND 9;"),
        generate("SELECT a IN (1, 7);"),
        generate("SELECT a NOT IN (1, 7);"),
        generate("SELECT a LIKE 'x';"),
        generate("SELECT CAST(a AS TEXT);"),
        generate("SELECT length(a);"),
        generate("SELECT upper(a);"),
        generate("SELECT avg(a);"),
        generate("SELECT hex(a);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(between(&User::a, 1, 9)));",
                              "auto rows = storage.select(as_optional(!between(&User::a, 1, 9)));",
                              "auto rows = storage.select(as_optional(in(&User::a, {1, 7})));",
                              "auto rows = storage.select(as_optional(not_in(&User::a, {1, 7})));",
                              "auto rows = storage.select(as_optional(like(&User::a, \"x\")));",
                              "auto rows = storage.select(as_optional(cast<std::string>(&User::a)));",
                              "auto rows = storage.select(as_optional(length(&User::a)));",
                              "auto rows = storage.select(as_optional(upper(&User::a)));",
                              "auto rows = storage.select(as_optional(avg(&User::a)));",
                              "auto rows = storage.select(hex(&User::a));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "NULL", ""});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"1", "0", "1", "0", "0", "7", "1", "7", "7", "37"});
}

// sqlite_orm types `lag`, `lead`, `first_value`, `last_value` and `nth_value` as their value argument
// and `avg` as `double`, so where the window answers NULL over a NOT NULL column the row reached the
// caller as 0. Expected values checked against sqlite3 3.51 over `user(a INTEGER NOT NULL)` holding
// the one row 7: a window of one row reaches no row before or after it, an explicit frame of the row
// before it is empty, and a frame of one row has no second one; before the widening the six NULL
// rows read back as 0. The last two columns are the counter-check: `lag(a, 1, 0)` answers its default
// and `first_value(a)` over the default frame the row itself, so neither is widened.
TEST_CASE("runtime: a window function over a NOT NULL column reads the NULL back") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT lag(a) OVER () FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT lead(a) OVER () FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT lag(a + 1) OVER () FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT first_value(a) OVER (ROWS BETWEEN 1 "
                            "PRECEDING AND 1 PRECEDING) FROM user;")
            .code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT nth_value(a, 2) OVER () FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT avg(a) OVER (ROWS BETWEEN 1 PRECEDING AND 1 "
                            "PRECEDING) FROM user;")
            .code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT lag(a, 1, 0) OVER () FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT first_value(a) OVER () FROM user;").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(lag(&User::a).over()));",
                "auto rows = storage.select(as_optional(lead(&User::a).over()));",
                "auto rows = storage.select(as_optional(lag(c(&User::a) + 1).over()));",
                "auto rows = storage.select(as_optional(first_value(&User::a).over(sqlite_orm::rows(preceding(1), "
                "preceding(1)))));",
                "auto rows = storage.select(as_optional(nth_value(&User::a, 2).over()));",
                "auto rows = storage.select(as_optional(avg(&User::a).over(sqlite_orm::rows(preceding(1), "
                "preceding(1)))));",
                "auto rows = storage.select(lag(&User::a, 1, 0).over());",
                "auto rows = storage.select(first_value(&User::a).over());",
            });
    REQUIRE(selectedValues(statements) ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "0", "7"});
}

// Most built-ins answer NULL over arguments that hold none, and sqlite_orm types the call by the
// return type the function declares, so the row reached the caller as 0 / "" — and an operator over
// such a call is typed by the operator alone and lost the NULL the same way. Every value here is
// what libsqlite3 3.45.1 answers, the version this project links; before the widening the NULL rows
// read back as 0, "", 0, "", 0, 0. The last two columns are the counter-check: `upper` and `length`
// answer NULL for no reason other than a NULL argument, so a spelled-out argument leaves them plain
// and they read back as they always did.
// A `||` over a call is read back in "runtime: a concatenation over a built-in call or an
// arithmetic operand returns the values SQLite computes".
TEST_CASE("runtime: a built-in that answers NULL over spelled-out arguments reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT nullif(1, 1) + 1;"),
        generate("SELECT date('bogus');"),
        generate("SELECT julianday('bogus');"),
        generate("SELECT strftime('%Y', 'bogus');"),
        generate("SELECT unicode('');"),
        generate("SELECT unicode('') + 1;"),
        generate("SELECT upper('a');"),
        generate("SELECT length('x');"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(nullif(1, 1) + 1));",
                              "auto rows = storage.select(as_optional(date(\"bogus\")));",
                              "auto rows = storage.select(as_optional(julianday(\"bogus\")));",
                              "auto rows = storage.select(as_optional(sqlite_orm::strftime(\"%Y\", \"bogus\")));",
                              "auto rows = storage.select(as_optional(unicode(\"\")));",
                              "auto rows = storage.select(as_optional(unicode(\"\") + 1));",
                              "auto rows = storage.select(upper(\"a\"));",
                              "auto rows = storage.select(length(\"x\"));",
                          });
    REQUIRE(selectedValues(statements) ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "A", "1"});
}

// A unary plus is dropped, so a result column under one is read back exactly the way the bare
// operand is: the same code, and so the same value and the same NULL. sqlite3 3.51 over
// `users(a INTEGER)` answers `+a` and `+upper(a)` with 7 and '7' on the row a = 7, and with NULL
// on the row a = NULL.
TEST_CASE("runtime: a result column under a unary plus reads back as the bare operand does") {
    const std::vector<std::string> statements{
        generate("SELECT +a;"),
        generate("SELECT a;"),
        generate("SELECT +upper(a);"),
        generate("SELECT upper(a);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(&User::a);",
                              "auto rows = storage.select(&User::a);",
                              "auto rows = storage.select(as_optional(upper(&User::a)));",
                              "auto rows = storage.select(as_optional(upper(&User::a)));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"7", "7", "7", "7"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL"});
}

// `operator!` keeps the `c(...)` its operand carries, and the walk that collects the tables a
// statement reads stops at that wrapper, so `storage.select(not c(&User::a))` runs as
// `SELECT NOT "users"."a"` with no FROM clause at all and throws. A column under a NOT is
// generated as `column<T>(&T::a)` for that reason, and a unary plus between the two has to pass
// the request on rather than reset it. sqlite3 3.51 over `users(a INTEGER)` holding 7 answers both
// `NOT a` and `NOT +a` with 0.
TEST_CASE("runtime: a unary plus under a NOT keeps the column form the table walk reads") {
    const std::vector<std::string> statements{
        generate("SELECT NOT a;"),
        generate("SELECT NOT +a;"),
        generate("SELECT NOT + +a;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(not column<User>(&User::a)));",
                              "auto rows = storage.select(as_optional(not column<User>(&User::a)));",
                              "auto rows = storage.select(as_optional(not column<User>(&User::a)));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"0", "0", "0"});
}

// SQLite's parser reads the sign of a minus through a unary plus, so `-+9223372036854775807` is
// the INTEGER `-9223372036854775807` rather than a subtraction computed in a double, which would
// hand the caller -9223372036854775808. sqlite3 3.51 answers `-+1` with -1 and
// `-+9223372036854775807` with -9223372036854775807.
TEST_CASE("runtime: a sign folded through a unary plus keeps the whole int64") {
    const std::vector<std::string> statements{
        generate("SELECT -+1;"),
        generate("SELECT -+9223372036854775807;"),
        generate("SELECT -9223372036854775807;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(-1);",
                              "auto rows = storage.select(-9223372036854775807);",
                              "auto rows = storage.select(-9223372036854775807);",
                          });
    REQUIRE(selectedValues(statements) ==
            std::vector<std::string>{"-1", "-9223372036854775807", "-9223372036854775807"});
}

// A NaN is the one value SQLite has no storage class for, so a computation that runs into one is
// stored as NULL, and `+`, `-` and `*` answer NULL over operands that are none. sqlite_orm types
// them `double`, so the first four rows reached the caller as 0. Every value here is what
// libsqlite3 3.45.1 answers, the version this project links. `9e999` is an infinity the literal's
// own text carries, the shape the magnitude bound above it cannot answer for. The last four are the
// counter-check: an infinity of its own is a REAL SQLite carries back as it is, and arithmetic that
// cannot reach one is left plain and reads back as it always did. C++ has no literal for the value
// `9e999` names, so it reaches the generated code as `std::numeric_limits<double>::infinity()`,
// which is what these rows run.
TEST_CASE("runtime: an arithmetic result column that overflows into a NaN reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT 0 * (1e300 * 1e300);"),
        generate("SELECT 0.0 * (1e300 * 1e300);"),
        generate("SELECT 1e300 * 1e300 - 1e300 * 1e300;"),
        generate("SELECT (1e300 * 1e300) / (1e300 * 1e300);"),
        generate("SELECT 9e999 - 9e999;"),
        generate("SELECT 0 * 9e999;"),
        generate("SELECT 1e300 * 1e300;"),
        generate("SELECT 9e999;"),
        generate("SELECT 0 * 1e300;"),
        generate("SELECT 1.5 + 2.5;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(c(0) * (c(1e300) * 1e300)));",
                "auto rows = storage.select(as_optional(c(0.0) * (c(1e300) * 1e300)));",
                "auto rows = storage.select(as_optional(c(1e300) * 1e300 - c(1e300) * 1e300));",
                "auto rows = storage.select(as_optional(c(1e300) * 1e300 / (c(1e300) * 1e300)));",
                "auto rows = storage.select(as_optional(c(std::numeric_limits<double>::infinity()) - "
                "std::numeric_limits<double>::infinity()));",
                "auto rows = storage.select(as_optional(c(0) * std::numeric_limits<double>::infinity()));",
                "auto rows = storage.select(c(1e300) * 1e300);",
                "auto rows = storage.select(std::numeric_limits<double>::infinity());",
                "auto rows = storage.select(c(0) * 1e300);",
                "auto rows = storage.select(c(1.5) + 2.5);",
            });
    REQUIRE(selectedValues(statements) ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "NULL", "inf", "inf", "0", "4"});
}

// sqlite_orm reads the operand types to decide what an AND or an OR may build at all: `operator&&`
// is declared only where one operand is a condition or an operator argument, and `or_()` asserts
// that both of its arguments are operands it recognizes. A pair of arithmetic operands is neither,
// and a CURRENT_DATE / CURRENT_TIME / CURRENT_TIMESTAMP is recognized nowhere, so `a + 1 AND a + 2`
// and `a OR CURRENT_DATE` used to reach the user as code that does not compile — `no match for
// operator&&` and `or_() arguments must be bindable values or sqlite_orm-recognized operands`.
// The operand that carries the pair is handed over `c()`-wrapped now, and `or_()`, `and_()` and
// `operator&&` all unwrap a `quoted_expression_t` right back to the expression it holds, so the
// condition built — and the SQL it serializes to — is the one the bare operand would have built.
// The two ORs over arithmetic operands are the counter-check: `or_()` took them before this change
// and takes them unquoted still. Values checked against sqlite3 3.51 over `users(a INTEGER)`
// holding one row with a = 7; CURRENT_DATE is a text whose leading digits are the year, which
// SQLite reads as a true value whatever the day is.
TEST_CASE("runtime: an AND or an OR over operands sqlite_orm does not recognize returns the values SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT (a + 1) AND (a + 2);"),
        generate("SELECT (a - 7) AND (a + 2);"),
        generate("SELECT (a || 'x') AND (a || 'y');"),
        generate("SELECT (a & 1) AND (a & 2);"),
        generate("SELECT ~a AND -a;"),
        generate("SELECT (SELECT 0) AND (a + 1);"),
        generate("SELECT NULL AND (a + 1);"),
        generate("SELECT CURRENT_TIMESTAMP AND a;"),
        generate("SELECT a OR CURRENT_DATE;"),
        generate("SELECT 0 OR CURRENT_DATE;"),
        generate("SELECT (a + 1) OR (a + 2);"),
        generate("SELECT (a - 7) OR (a - 7);"),
        generate("SELECT (row_number() OVER ()) OR a;"),
        generate("SELECT (sum(a) OVER ()) AND (a + 1);"),
        generate("SELECT (count(a) FILTER (WHERE a > 0)) OR a;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(c(c(&User::a) + 1) and c(&User::a) + 2));",
                "auto rows = storage.select(as_optional(c(c(&User::a) - 7) and c(&User::a) + 2));",
                "auto rows = storage.select(as_optional(c(c(&User::a) || \"x\") and (c(&User::a) || \"y\")));",
                "auto rows = storage.select(as_optional(c(c(&User::a) & 1) and c(&User::a) & 2));",
                "auto rows = storage.select(as_optional(c(~c(&User::a)) and (c(0) - c(&User::a))));",
                "auto rows = storage.select(as_optional(c(select(0)) and c(&User::a) + 1));",
                "auto rows = storage.select(as_optional(c(nullptr) and c(&User::a) + 1));",
                "auto rows = storage.select(as_optional(c(current_timestamp()) and &User::a));",
                "auto rows = storage.select(as_optional(or_(&User::a, c(current_date()))));",
                "auto rows = storage.select(or_(0, c(current_date())));",
                "auto rows = storage.select(as_optional(or_(c(&User::a) + 1, c(&User::a) + 2)));",
                "auto rows = storage.select(as_optional(or_(c(&User::a) - 7, c(&User::a) - 7)));",
                "auto rows = storage.select(as_optional(or_(c(row_number().over()), &User::a)));",
                "auto rows = storage.select(as_optional(c(sum(&User::a).over()) and c(&User::a) + 1));",
                "auto rows = storage.select(as_optional(or_(c(count(&User::a).filter(where(c(&User::a) > 0))), "
                "&User::a)));",
            });
    REQUIRE(selectedValues(statements, "int", "7") ==
            std::vector<std::string>{"1", "0", "1", "1", "1", "0", "NULL", "1", "1", "1", "1", "0", "1", "1", "1"});
}

// The concatenation `operator||` is declared only where one operand is a concatenation or an
// operator argument, and a built-in call is an operator argument only on the C++20 path of the
// sqlite_orm headers: Apple clang lacks `consteval`, gets the legacy `builtin_function_t` and
// rejected `date("bogus") || "x"` — `invalid operands to binary expression` — while g++ built it.
// An arithmetic operand finds no overload on any compiler. The operand that carries the pair is
// handed over `c()`-wrapped now, and `operator||` unwraps it right back, so the SQL is the one the
// bare operand would have given; an AND over a built-in call takes the same quote. Values checked
// against sqlite3 3.51 over `users(a INTEGER)` holding one row with a = 7. Run with the headers
// forced onto their legacy path (`-U__cpp_consteval`) as well as on the default one.
TEST_CASE("runtime: a concatenation over a built-in call or an arithmetic operand returns the values SQLite computes") {
    const std::vector<std::string> statements{
        generate("SELECT date('bogus') || 'x';"),
        generate("SELECT upper('a') || 'x';"),
        generate("SELECT upper(a) || lower(a) || 'x';"),
        generate("SELECT (a + 1) || 'x';"),
        generate("SELECT abs(a) || a;"),
        generate("SELECT '{\"x\":5}' ->> 'x' || 'y';"),
        generate("SELECT abs(a) AND 1;"),
        generate("SELECT upper('a') AND 1;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(c(date(\"bogus\")) || \"x\"));",
                "auto rows = storage.select(c(upper(\"a\")) || \"x\");",
                "auto rows = storage.select(as_optional(c(upper(&User::a)) || lower(&User::a) || \"x\"));",
                "auto rows = storage.select(as_optional(c(c(&User::a) + 1) || \"x\"));",
                "auto rows = storage.select(as_optional(c(sqlite_orm::abs(&User::a)) || &User::a));",
                "auto rows = storage.select(as_optional(c(json_extract<std::string>(\"{\\\"x\\\":5}\", \"$.x\")) || "
                "\"y\"));",
                "auto rows = storage.select(as_optional(c(sqlite_orm::abs(&User::a)) and 1));",
                "auto rows = storage.select(c(upper(\"a\")) and 1);",
            });
    REQUIRE(selectedValues(statements, "int", "7") ==
            std::vector<std::string>{"NULL", "Ax", "77x", "8x", "77", "5y", "1", "0"});
}

// A MATCH is the one of these forms that cannot be run here: sqlite_orm generates `match_t` for
// both spellings, and SQLite answers `unable to use function MATCH in the requested context` for
// every table that is not an FTS one — and for an FTS one too, once the MATCH stands under an OR
// in the result column. It is stored all the same, in a trigger WHEN and in a view `--db` reads,
// and compiling is what it has to prove: `match_t` derives from nothing at all, so neither `or_()`
// nor `operator&&` took it before this change. The third statement is the counter-check — a
// condition beside it carries the pair, and that MATCH is left as it was written. The last two
// are a MATCH beside a bare column, on either side (card 1867275410044093907): neither operand is
// a condition, so the OR is the call, and only the MATCH needs the `c()`.
TEST_CASE("runtime: an AND or an OR over a MATCH compiles") {
    const std::vector<std::string> statements{
        generate("SELECT a MATCH 'x' OR a MATCH 'y';"),
        generate("SELECT match('x', a) AND match('y', a);"),
        generate("SELECT a MATCH 'x' OR a = 1;"),
        generate("SELECT a MATCH 'x' OR a;"),
        generate("SELECT a OR a MATCH 'x';"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(or_(c(match(&User::a, \"x\")), c(match(&User::a, \"y\")))));",
                "auto rows = storage.select(as_optional(c(match(&User::a, \"x\")) and match(&User::a, \"y\")));",
                "auto rows = storage.select(as_optional(match(&User::a, \"x\") or c(&User::a) == 1));",
                "auto rows = storage.select(as_optional(or_(c(match(&User::a, \"x\")), &User::a)));",
                "auto rows = storage.select(as_optional(or_(&User::a, c(match(&User::a, \"x\")))));",
            });
    requireSelectsCompile(statements);
}

// sqlite_orm's `between(A, T, T)` deduces one C++ type from both bounds, so an `int` bound next to
// a 64-bit one did not compile at all — `between(&User::a, 1, 3000000000)` is the `no matching
// function` this test would have failed to build on. The `int64_t` cast that gives them one type
// has to leave the values alone, and a TEXT column is where that is visible: SQLite applies the
// column's affinity to a bound with none of its own, and '1' compares against the text '1' an
// INTEGER bound becomes rather than against the '1.0' a REAL one would. Every value here is what
// sqlite3 3.45.1 and 3.51 answer for the same SQL.
//
// Casting the narrower bound alone is not enough, which only a platform where `int64_t` is a
// `long long` shows: a 64-bit constant is a `long` there, and `3000000000` next to
// `static_cast<int64_t>(1)` is two types again. So the cast goes on both, and the
// `3000000000 AND 0xFFFFFFFF` pair is the one where neither bound is an `int` and the two are
// still not one type. The two hex pairs at the end run the line the width of a signed hex bound
// is read off: `0x100000000` is not an `int` and takes the cast next to one, and is the type a
// 64-bit decimal constant is, so next to that one it is left alone and still has to build.
TEST_CASE("runtime: BETWEEN bounds of two integer widths read back as SQLite computes them") {
    const std::vector<std::string> statements{
        generate("SELECT a BETWEEN 1 AND 3000000000;"),
        generate("SELECT a BETWEEN 3000000000 AND 4000000000;"),
        generate("SELECT a BETWEEN 1 AND TRUE;"),
        generate("SELECT a BETWEEN 1 AND 0xFFFFFFFF;"),
        generate("SELECT a BETWEEN -1 AND 3000000000;"),
        generate("SELECT a BETWEEN 3000000000 AND 0xFFFFFFFF;"),
        generate("SELECT a BETWEEN 1 AND 0x100000000;"),
        generate("SELECT a BETWEEN 0x100000000 AND 3000000000;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(between(&User::a, static_cast<int64_t>(1), "
                "static_cast<int64_t>(3000000000))));",
                "auto rows = storage.select(as_optional(between(&User::a, 3000000000, 4000000000)));",
                "auto rows = storage.select(as_optional(between(&User::a, static_cast<int64_t>(1), "
                "static_cast<int64_t>(true))));",
                "auto rows = storage.select(as_optional(between(&User::a, static_cast<int64_t>(1), "
                "static_cast<int64_t>(0xFFFFFFFF))));",
                "auto rows = storage.select(as_optional(between(&User::a, static_cast<int64_t>(-1), "
                "static_cast<int64_t>(3000000000))));",
                "auto rows = storage.select(as_optional(between(&User::a, static_cast<int64_t>(3000000000), "
                "static_cast<int64_t>(0xFFFFFFFF))));",
                "auto rows = storage.select(as_optional(between(&User::a, static_cast<int64_t>(1), "
                "static_cast<int64_t>(0x100000000))));",
                "auto rows = storage.select(as_optional(between(&User::a, 0x100000000, 3000000000)));",
            });
    REQUIRE(selectedValues(statements, "int64_t", "2147483648") ==
            std::vector<std::string>{"1", "0", "0", "1", "1", "0", "1", "0"});
    REQUIRE(selectedValues(statements, "std::string", "\"1\"") ==
            std::vector<std::string>{"1", "0", "1", "1", "1", "0", "1", "0"});
    // Building these once says nothing about the platform the tests do not run on, and this is
    // the bug: the cast the generator used to put on the narrower bound alone builds here, where
    // an `int64_t` is a `long` and so is `3000000000`, and does not build where an `int64_t` is a
    // `long long`. Both spellings have to compile, whichever one this platform uses itself.
    REQUIRE(compilesWithInt64Spelled(statements, "long") == 0);
    REQUIRE(compilesWithInt64Spelled(statements, "long long") == 0);
}

// sqlite_orm's `in(A, std::initializer_list<E>)` deduces one C++ type from every value of the
// list, so an `int` value next to a 64-bit one did not compile at all — `in(&User::a, {1,
// 3000000000})` is the `no matching function` this test would have failed to build on. The
// `int64_t` cast that gives them one type has to leave the values alone, and a TEXT column is
// where that is visible: SQLite applies the column's affinity to a value with none of its own,
// and '1' compares against the text '1' an INTEGER value becomes rather than against the '1.0' a
// REAL one would. Every value here is what sqlite3 3.45.1 and 3.51 answer for the same SQL.
//
// Casting the narrower values alone is not enough, which only a platform where `int64_t` is a
// `long long` shows: a 64-bit constant is a `long` there, and `3000000000` next to
// `static_cast<int64_t>(1)` is two types again. So the cast goes on every value, and the
// `3000000000, 0xFFFFFFFF` list is the one where no value is an `int` and the two are still not
// one type. The two hex lists that follow run the line the width of a signed hex value is read
// off: `0x100000000` is not an `int` and takes the cast next to one, and is the type a 64-bit
// decimal constant is, so next to that one it is left alone and still has to build. The last two
// are the forms the card reports: the hex list that mixes an `int` with a cast `int64_t`, and the
// empty list, which has no value to deduce `E` from at all and is spelled as an empty vector. The
// last one is one type already and is widened all the same: a list of `bool` values comes out a
// `std::vector<bool>`, which is the one vector the walk over a statement's bound values cannot
// read, so it too has to be a vector of something else to run at all.
TEST_CASE("runtime: IN list values of two integer widths read back as SQLite computes them") {
    const std::vector<std::string> statements{
        generate("SELECT a IN (1, 3000000000);"),
        generate("SELECT a IN (1, 2147483648);"),
        generate("SELECT a IN (1, TRUE);"),
        generate("SELECT a IN (1, 0xFFFFFFFF);"),
        generate("SELECT a IN (-1, 3000000000);"),
        generate("SELECT a IN (3000000000, 0xFFFFFFFF);"),
        generate("SELECT a IN (1, 0x100000000);"),
        generate("SELECT a IN (0x100000000, 3000000000);"),
        generate("SELECT a IN (1, 2, 0xDEADBEEF);"),
        generate("SELECT a IN ();"),
        generate("SELECT a IN (TRUE, FALSE);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "static_cast<int64_t>(3000000000)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "static_cast<int64_t>(2147483648)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "static_cast<int64_t>(true)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "static_cast<int64_t>(0xFFFFFFFF)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(-1), "
                              "static_cast<int64_t>(3000000000)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(3000000000), "
                              "static_cast<int64_t>(0xFFFFFFFF)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "static_cast<int64_t>(0x100000000)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {0x100000000, 3000000000})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "static_cast<int64_t>(2), static_cast<int64_t>(0xDEADBEEF)})));",
                              "auto rows = storage.select(in(&User::a, std::vector<int64_t>{}));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(true), "
                              "static_cast<int64_t>(false)})));",
                          });
    REQUIRE(selectedValues(statements, "int64_t", "2147483648") ==
            std::vector<std::string>{"0", "1", "0", "0", "0", "0", "0", "0", "0", "0", "0"});
    REQUIRE(selectedValues(statements, "std::string", "\"1\"") ==
            std::vector<std::string>{"1", "1", "1", "1", "0", "0", "1", "0", "1", "0", "1"});
    // Building these once says nothing about the platform the tests do not run on, and this is
    // the bug: the cast is what gives the values one type, and which type a 64-bit constant is
    // differs between a platform where an `int64_t` is a `long` and one where it is a
    // `long long`. Both spellings have to compile, whichever one this platform uses itself.
    REQUIRE(compilesWithInt64Spelled(statements, "long") == 0);
    REQUIRE(compilesWithInt64Spelled(statements, "long long") == 0);
}

// An empty list answers without looking at its operand: sqlite3 3.51 gives 0 for `x IN ()` and 1
// for `x NOT IN ()` over every `x`, a NULL one included — `NULL IN ()` is 0 and `NULL NOT IN ()`
// is 1, not the NULL a non-empty list answers over a NULL operand. The operand is still spelled
// out rather than the predicate folded to a constant, so an operand with a side effect is still
// evaluated the way the SQL asks for — `random()` is that operand, and it answers 0 and 1 too. The empty vector names a type and serializes to the same
// `IN ()`, so the values below are SQLite's own, in a select list and in a WHERE alike, over a
// NULL row and a 7 one.
TEST_CASE("runtime: an empty IN list is 0 and an empty NOT IN list 1 whatever the operand") {
    const std::vector<std::string> statements{
        generate("SELECT a IN ();"),
        generate("SELECT a NOT IN ();"),
        generate("SELECT NULL IN ();"),
        generate("SELECT NULL NOT IN ();"),
        generate("SELECT a + 1 NOT IN ();"),
        generate("SELECT random() IN ();"),
        generate("SELECT random() NOT IN ();"),
        generate("SELECT count(*) FROM user WHERE a IN ();"),
        generate("SELECT count(*) FROM user WHERE a NOT IN ();"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(in(&User::a, std::vector<int64_t>{}));",
                              "auto rows = storage.select(not_in(&User::a, std::vector<int64_t>{}));",
                              "auto rows = storage.select(in(nullptr, std::vector<int64_t>{}));",
                              "auto rows = storage.select(not_in(nullptr, std::vector<int64_t>{}));",
                              "auto rows = storage.select(not_in(c(&User::a) + 1, std::vector<int64_t>{}));",
                              "auto rows = storage.select(in(sqlite_orm::random(), std::vector<int64_t>{}));",
                              "auto rows = storage.select(not_in(sqlite_orm::random(), std::vector<int64_t>{}));",
                              "auto rows = storage.select(count<User>(), where(in(&User::a, "
                              "std::vector<int64_t>{})));",
                              "auto rows = storage.select(count<User>(), where(not_in(&User::a, "
                              "std::vector<int64_t>{})));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"0", "1", "0", "1", "1", "0", "1", "0", "1"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"0", "1", "0", "1", "1", "0", "1", "0", "1"});
    REQUIRE(compilesWithInt64Spelled(statements, "long") == 0);
    REQUIRE(compilesWithInt64Spelled(statements, "long long") == 0);
}

// A bind parameter carries no type of its own, and the values beside it are widened all the same.
// It has to be that way for a list of `bool` values: `in(&User::a, {true, bindParam1})` has no
// working declaration at all — `bool bindParam1` builds the `std::vector<bool>` a statement cannot
// hold, and `int64_t bindParam1` is a second type beside the `bool`, `no matching function for
// call to 'in(...)'` — so leaving that list as written is a form nobody can run. Widened, the
// caller declares `int64_t bindParam1` and the whole list is one type, which is the contract the
// integer widths already give. Checked against the pinned sqlite_orm in both spellings of
// `int64_t`, because which of them a platform uses is what made these lists two types to begin
// with. SQLite carries TRUE and FALSE as the integers 1 and 0 (`SELECT typeof(TRUE), TRUE` is
// `integer|1` on 3.51), so the cast changes no value the statement binds.
TEST_CASE("runtime: IN list values beside a bind parameter are widened the caller can declare") {
    const std::vector<std::string> statements{
        generate("SELECT a IN (TRUE, ?);"),
        generate("SELECT a IN (?, FALSE);"),
        generate("SELECT a IN (TRUE, FALSE, ?);"),
        generate("SELECT a IN (1, ?, 3000000000);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(true), "
                              "bindParam1})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {bindParam1, "
                              "static_cast<int64_t>(false)})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(true), "
                              "static_cast<int64_t>(false), bindParam1})));",
                              "auto rows = storage.select(as_optional(in(&User::a, {static_cast<int64_t>(1), "
                              "bindParam1, static_cast<int64_t>(3000000000)})));",
                          });
    REQUIRE(compilesWithInt64Spelled(statements, "long", "int64_t bindParam1{};") == 0);
    REQUIRE(compilesWithInt64Spelled(statements, "long long", "int64_t bindParam1{};") == 0);
}

// sqlite_orm types COALESCE, IFNULL, NULLIF and IIF as the common C++ type of their arguments, so
// a call over arguments with no common type took the whole `storage.select(...)` down with it:
// `no type named 'type' in 'sqlite_orm::internal::column_result_t<…, common_argument_type<>…>'`.
// The generated type is `std::string`, which reads every storage class back as its text. Every
// value below is what libsqlite3 answers for the generated SQL over the same row — checked
// against sqlite3 3.51 — and the two column rows are the ones that show which branch was
// answered: over `a = NULL` the COALESCE falls through to the 1 and the NULLIF answers NULL,
// while over `a = 'hi'` both answer the text.
TEST_CASE("runtime: a call typed by the common type of its arguments reads its value back as text") {
    const std::vector<std::string> statements{
        generate("SELECT coalesce('x', 1);"),
        generate("SELECT ifnull('x', 2);"),
        generate("SELECT nullif('x', 1);"),
        generate("SELECT nullif('x', 'x');"),
        generate("SELECT iif(1, 'x', 2);"),
        generate("SELECT iif(0, 'x', 2);"),
        generateLastOfBatch("CREATE TABLE user(a TEXT); SELECT coalesce(a, 1) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a TEXT); SELECT nullif(a, 1) FROM user;").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(coalesce<std::string>(\"x\", 1));",
                              "auto rows = storage.select(ifnull<std::string>(\"x\", 2));",
                              "auto rows = storage.select(as_optional(nullif<std::string>(\"x\", 1)));",
                              // Two arguments of one type keep the type sqlite_orm deduces, and for
                              // NULLIF that one is an `std::optional` already.
                              "auto rows = storage.select(nullif(\"x\", \"x\"));",
                              "auto rows = storage.select(iif<std::string>(1, \"x\", 2));",
                              "auto rows = storage.select(iif<std::string>(0, \"x\", 2));",
                              "auto rows = storage.select(coalesce<std::string>(&User::a, 1));",
                              "auto rows = storage.select(as_optional(nullif<std::string>(&User::a, 1)));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "std::nullopt") ==
            std::vector<std::string>{"x", "x", "x", "NULL", "x", "2", "1", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "\"hi\"") ==
            std::vector<std::string>{"x", "x", "x", "NULL", "x", "2", "hi", "hi"});
}

// SQLite answers NULLIF with its first argument or with NULL and never with the second one, so a
// NULLIF over arguments with no common type spells the first argument's type: the number comes
// back as itself, not as its digits through the text fallback. Every value below is what
// libsqlite3 answers for the generated SQL over the same row, checked against sqlite3 3.51
// (`typeof(nullif(1, 'x'))` is `integer`, `typeof(nullif(2.5, 'x'))` is `real`).
TEST_CASE("runtime: a NULLIF is read back as its first argument") {
    const std::vector<std::string> statements{
        generate("SELECT nullif(1, 'x');"),
        generate("SELECT nullif(2.5, 'x');"),
        generate("SELECT nullif(3, x'01');"),
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT nullif(a, 'x') FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT nullif(a, 7.5) FROM user;").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(nullif<int>(1, \"x\")));",
                              "auto rows = storage.select(as_optional(nullif<double>(2.5, \"x\")));",
                              "auto rows = storage.select(as_optional(nullif<int>(3, std::vector<char>{'\\x01'})));",
                              "auto rows = storage.select(as_optional(nullif<int64_t>(&User::a, \"x\")));",
                              // An `std::optional<int64_t>` next to a plain `double` has a common
                              // type, and the call spells none.
                              "auto rows = storage.select(nullif(&User::a, 7.5));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "std::nullopt") ==
            std::vector<std::string>{"1", "2.5", "3", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "7") ==
            std::vector<std::string>{"1", "2.5", "3", "7", "7"});
}

// A NULLIF typed by its first argument is typed so for the call around it too: next to a text that
// call has no common type with it and falls back to text, and the generated code compiles. Every
// value below is what libsqlite3 answers for the generated SQL over the same row, checked against
// sqlite3 3.51 (`coalesce(nullif(a, 'x'), 'y')` is `7` over 7 and `y` over NULL).
TEST_CASE("runtime: a call around a NULLIF typed by its first argument") {
    const std::string schema = "CREATE TABLE user(a INTEGER); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT coalesce(nullif(a, 'x'), 'y') FROM user;").code,
        generateLastOfBatch(schema + "SELECT ifnull(nullif(a, 'x'), 'y') FROM user;").code,
        generateLastOfBatch(schema + "SELECT iif(1, nullif(a, 'x'), 'y') FROM user;").code,
        generateLastOfBatch(schema + "SELECT nullif(nullif(a, 'x'), 'y') FROM user;").code,
        generateLastOfBatch(schema + "SELECT coalesce(nullif(a, 'x'), 2.5) FROM user;").code,
        generate("SELECT coalesce(nullif(1, 'x'), 'y');"),
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "auto rows = storage.select(coalesce<std::string>(nullif<int64_t>(&User::a, \"x\"), "
            "\"y\"));",
            "auto rows = storage.select(ifnull<std::string>(nullif<int64_t>(&User::a, \"x\"), \"y\"));",
            "auto rows = storage.select(as_optional(iif<std::string>(1, nullif<int64_t>(&User::a, \"x\"), \"y\")));",
            "auto rows = storage.select(as_optional(nullif<int64_t>(nullif<int64_t>(&User::a, \"x\"), \"y\")));",
            "auto rows = storage.select(coalesce(nullif<int64_t>(&User::a, \"x\"), 2.5));",
            "auto rows = storage.select(coalesce<std::string>(nullif<int>(1, \"x\"), \"y\"));",
        });
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "7") ==
            std::vector<std::string>{"7", "7", "7", "7", "7", "1"});
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "std::nullopt") ==
            std::vector<std::string>{"y", "y", "NULL", "NULL", "2.5", "1"});
}

// A NULL carries no value of its own — SQLite answers such a call with one of the other arguments
// — and an `std::optional` is a wrapper around a value, not a value. So where every argument that
// carries one carries a NUMBER, the call is read back as the number those reduce to, and not as
// its digits through the text fallback: the generated type is the very one `std::common_type`
// would have answered had the NULL and the wrappers not been in the way. Every value below is what
// libsqlite3 answers for the generated SQL over the same row, checked against sqlite3 3.51.
TEST_CASE("runtime: a call whose arguments all carry a number reads that number back") {
    const std::vector<std::string> statements{
        generate("SELECT coalesce(NULL, 1);"),
        generate("SELECT coalesce(NULL, 2.5);"),
        generate("SELECT coalesce(NULL, 1, 2.5);"),
        generate("SELECT ifnull(NULL, 3);"),
        generate("SELECT iif(1, NULL, 2);"),
        generate("SELECT iif(0, NULL, 2);"),
        generate("SELECT nullif(NULL, 1);"),
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce(NULL, a) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT nullif(NULL, a) FROM user;").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(coalesce<int>(nullptr, 1));",
                              "auto rows = storage.select(coalesce<double>(nullptr, 2.5));",
                              "auto rows = storage.select(coalesce<double>(nullptr, 1, 2.5));",
                              "auto rows = storage.select(ifnull<int>(nullptr, 3));",
                              "auto rows = storage.select(as_optional(iif<int>(1, nullptr, 2)));",
                              "auto rows = storage.select(as_optional(iif<int>(0, nullptr, 2)));",
                              "auto rows = storage.select(as_optional(nullif<int>(nullptr, 1)));",
                              "auto rows = storage.select(as_optional(coalesce<int64_t>(nullptr, &User::a)));",
                              "auto rows = storage.select(as_optional(nullif<int64_t>(nullptr, &User::a)));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "std::nullopt") ==
            std::vector<std::string>{"1", "2.5", "1", "3", "NULL", "2", "NULL", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "7") ==
            std::vector<std::string>{"1", "2.5", "1", "3", "NULL", "2", "NULL", "7", "NULL"});
}

// An `std::optional<bool>` next to a plain number — a NOT NULL column or a constant — has a common
// type with it, and that type is the `std::optional<bool>`: the number converts into it and
// nothing converts back. Read through it, the 7 the row holds came back as 1. The call spells the
// number instead. Over the row (7, NULL) sqlite3 3.51 answers 7 for every statement below.
TEST_CASE("runtime: a number beside an optional bool is read back as that number") {
    const std::string schema = "CREATE TABLE t(i INTEGER NOT NULL, bo BOOLEAN); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT coalesce(i, bo) FROM t;").code,
        generateLastOfBatch(schema + "SELECT coalesce(bo, i) FROM t;").code,
        generateLastOfBatch(schema + "SELECT ifnull(bo, i) FROM t;").code,
        generateLastOfBatch(schema + "SELECT nullif(i, bo) FROM t;").code,
        generateLastOfBatch(schema + "SELECT coalesce(bo, 7) FROM t;").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(coalesce<int64_t>(&T::i, &T::bo)));",
                              "auto rows = storage.select(as_optional(coalesce<int64_t>(&T::bo, &T::i)));",
                              "auto rows = storage.select(as_optional(ifnull<int64_t>(&T::bo, &T::i)));",
                              "auto rows = storage.select(as_optional(nullif<int64_t>(&T::i, &T::bo)));",
                              "auto rows = storage.select(coalesce<int>(&T::bo, 7));",
                          });
    REQUIRE(integerBesideBooleanValues(statements) == std::vector<std::string>{"7", "7", "7", "7", "7"});

    // What the same calls read back without the spelling: the value is 1 and nothing says so.
    REQUIRE(integerBesideBooleanValues({"auto rows = storage.select(coalesce(&T::i, &T::bo));",
                                        "auto rows = storage.select(coalesce(&T::bo, 7));"}) ==
            std::vector<std::string>{"1", "1"});
}

// `int64_t` and `double` carry nothing of each other, so a call holding both is read back as
// text rather than as one of them. A `double` would take every integer past 2^53 down with it —
// the counterfactual statement below is the very code the other reduction would have generated,
// and it answers 9.0072e+15 where sqlite3 3.51 answers 9007199254740993 with typeof `integer`.
// The text fallback carries the value whole, and the report at the result column says the digits
// are what comes back.
TEST_CASE("runtime: an integer beside a REAL is read back through text without rounding") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce(NULL, a, 1.5) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce(NULL, a, 1) FROM user;").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(coalesce<std::string>(nullptr, &User::a, 1.5));",
                              "auto rows = storage.select(coalesce<int64_t>(nullptr, &User::a, 1));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "9007199254740993") ==
            std::vector<std::string>{"9007199254740993", "9007199254740993"});

    // What the same call spelled `<double>` reads back: the value is off by one and nothing says so.
    REQUIRE(selectedValues({"auto rows = storage.select(as_optional(coalesce<double>(nullptr, &User::a, 1.5)));"},
                           "std::optional<int64_t>",
                           "9007199254740993") == std::vector<std::string>{"9.0072e+15"});
}

// A COALESCE over a `sum` reads the integer SQLite answers back whole: sqlite3 3.51 answers
// `coalesce(sum(a) OVER (), 1)` over a row holding 9007199254740993 with that very integer, typeof
// `integer`, which the `double` sqlite_orm declares `sum` with would round to 9.0072e+15.
TEST_CASE("runtime: a call over an std::unique_ptr aggregate reads the integer back whole") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce(sum(a) OVER (), 1) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce(max(a), 1) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce((SELECT sum(a) FROM user), 1) FROM user;")
            .code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(coalesce<int64_t>(sum(&User::a).over(), 1));",
                              "auto rows = storage.select(coalesce<int64_t>(max(&User::a), 1));",
                              "auto rows = storage.select(coalesce<int64_t>(select(sum(&User::a)), 1), from<User>());",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "9007199254740993") ==
            std::vector<std::string>{"9007199254740993", "9007199254740993", "9007199254740993"});
}

// A `length` next to a `sum` is the `int` the pinned headers declare it with, so the call is spelled
// `coalesce<int64_t>` and the integer SQLite answers comes back whole: sqlite3 3.51 answers
// `coalesce(sum(a), length(a))` over a row holding 9007199254740993 with that integer, and
// `coalesce(sum(a) FILTER (WHERE a < 0), length(a))` with the 16 digits `length` counts.
TEST_CASE("runtime: a built-in declared an int next to an std::unique_ptr aggregate reads the integer back") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT coalesce(sum(a), length(a)) FROM user;").code,
        generateLastOfBatch(
            "CREATE TABLE user(a INTEGER); SELECT coalesce(sum(a) FILTER (WHERE a < 0), length(a)) FROM user;")
            .code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(coalesce<int64_t>(sum(&User::a), length(&User::a))));",
                "auto rows = storage.select(as_optional(coalesce<int64_t>(sum(&User::a).filter(where(c(&User::a) < "
                "0)), length(&User::a))));",
            });
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "9007199254740993") ==
            std::vector<std::string>{"9007199254740993", "16"});
}

// A call in a subquery over a FROM of its own spells its result type, and the result column is
// widened around it: left unwidened, the spelled `std::string` read the NULL back as the empty
// string. sqlite3 3.51 answers NULL for `(SELECT nullif(a, 1) FROM user)` over a row holding NULL,
// and NULLIF answers NULL for a NULL first argument. The last statement is the counterfactual — the
// code the missing widening generated — and it prints the empty line the value came back as.
TEST_CASE("runtime: a subquery with a FROM of its own reads its NULL back") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a TEXT); SELECT (SELECT nullif(a, 1) FROM user) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a TEXT); SELECT (SELECT coalesce(a, 1) FROM user) FROM user;").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(select(nullif<std::string>(&User::a, 1))), from<User>());",
                "auto rows = storage.select(as_optional(select(coalesce<std::string>(&User::a, 1))), from<User>());",
            });
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "1"});
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "\"hi\"") == std::vector<std::string>{"hi", "hi"});

    // What the same statement read back without the widening hands the caller: an empty string
    // where the row held NULL, and nothing says so.
    REQUIRE(selectedValues({"auto rows = storage.select(select(nullif<std::string>(&User::a, 1)), from<User>());"},
                           "std::optional<std::string>",
                           "std::nullopt") == std::vector<std::string>{""});
}

// A select with no FROM of its own that names a table is left out, because the code sqlite_orm has
// for it reads something else. Over `users` holding 1, 2 and 3, sqlite3 3.51 answers
// `SELECT (SELECT a) FROM users` with 1,2,3, `SELECT (SELECT count(*) FROM users)` with the single
// row 3, and `SELECT a FROM users WHERE EXISTS (SELECT a WHERE a > 1)` with 2,3. The code generated
// for them before — the counterfactuals below — gives each select the FROM its code names, and
// reads the first row for every row, the count once per row, and every row. The two statements
// that stay generated are the forms that do name a FROM, and they read what sqlite3 reads.
TEST_CASE("runtime: a subquery with no FROM of its own is left out rather than read off the first row") {
    REQUIRE(generate("SELECT (SELECT a) FROM users;").empty());
    REQUIRE(generate("SELECT (SELECT count(*) FROM users);") == "/* SELECT without FROM */");
    REQUIRE(generate("SELECT a FROM users WHERE EXISTS (SELECT a WHERE a > 1);").empty());

    const std::vector<std::string> statements{
        generate("SELECT (SELECT a FROM users) FROM users;"),
        generate("SELECT a FROM users;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(select(&Users::a), from<Users>());",
                              "auto rows = storage.select(&Users::a);",
                          });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,1,1", "1,2,3"});

    REQUIRE(selectedRowValues({
                "auto rows = storage.select(select(&Users::a), from<Users>());",
                "auto rows = storage.select(select(count<Users>()));",
                "auto rows = storage.select(&Users::a, where(exists(select(&Users::a, where(c(&Users::a) > 1)))));",
            }) == std::vector<std::string>{"1,1,1", "3,3,3", "1,2,3"});
}

// The same select in an UPDATE writes rather than reads, and the first row's value went into every
// row. Over `users` holding 1, 2 and 3, sqlite3 3.51 leaves `UPDATE users SET a = (SELECT a * 10)`
// with 10,20,30 and `DELETE FROM users WHERE a = (SELECT a WHERE a > 1)` with 1. The code generated
// for them before — the counterfactuals below — ran as `(SELECT "users"."a" * 10 FROM "users")` and
// `(SELECT "users"."a" FROM "users" WHERE …)`, and left 10,10,10 and 1,3. The UPDATE over a
// FROM of its own stays generated and writes what sqlite3 writes, 3,3,3.
TEST_CASE("runtime: an UPDATE through a subquery with no FROM of its own is left out rather than writing the first "
          "row everywhere") {
    REQUIRE(generate("UPDATE users SET a = (SELECT a * 10);").empty());
    REQUIRE(generate("DELETE FROM users WHERE a = (SELECT a WHERE a > 1);").empty());

    const std::string updateOverOwnFrom = generate("UPDATE users SET a = (SELECT max(a) FROM users);");
    REQUIRE(updateOverOwnFrom == "storage.update_all(set(c(&Users::a) = select(max(&Users::a))));");
    REQUIRE(selectedRowValues({updateOverOwnFrom + " auto rows = storage.select(&Users::a);"}) ==
            std::vector<std::string>{"3,3,3"});

    REQUIRE(selectedRowValues({"storage.update_all(set(c(&Users::a) = select(c(&Users::a) * 10))); auto rows = "
                               "storage.select(&Users::a);"}) == std::vector<std::string>{"10,10,10"});
    REQUIRE(selectedRowValues({"storage.remove_all<Users>(where(c(&Users::a) == select(&Users::a, where(c(&Users::a) > "
                               "1)))); auto rows = storage.select(&Users::a);"}) == std::vector<std::string>{"1,3"});
}

// The alias of an UPDATE or a DELETE answers to every spelling of its name, in the statement and
// in a subquery of it. Run in turn over `users` holding 1, 2 and 3, sqlite3 3.51.0 leaves 1,20,3
// after `UPDATE users AS "u" SET a = U.a * 10 WHERE [u].a = 2`, 20,3 after `DELETE FROM users AS u
// WHERE EXISTS (SELECT 1 FROM users AS v WHERE v.a = "U".a + 2)` and 3 after `DELETE FROM users AS
// 'u' WHERE u.a > 10`. Such a reference used to come out `&U::a` and did not compile.
TEST_CASE("runtime: a DML table alias spelled otherwise reads the row being changed") {
    const std::vector<std::string> statements{
        generate("UPDATE users AS \"u\" SET a = U.a * 10 WHERE [u].a = 2;") + " " + generate("SELECT a FROM users;"),
        generate("DELETE FROM users AS u WHERE EXISTS (SELECT 1 FROM users AS v WHERE v.a = \"U\".a + 2);") + " " +
            generate("SELECT a FROM users;"),
        generate("DELETE FROM users AS 'u' WHERE u.a > 10;") + " " + generate("SELECT a FROM users;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.update_all(set(c(&Users::a) = c(&Users::a) * 10), where(c(&Users::a) == 2)); auto rows = "
                "storage.select(&Users::a);",
                "storage.remove_all<Users>(where(exists(select(1, from<alias_a<Users>>(), "
                "where(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 2))))); auto rows = "
                "storage.select(&Users::a);",
                "storage.remove_all<Users>(where(c(&Users::a) > 10)); auto rows = storage.select(&Users::a);",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,20,3", "20,3", "3"});
}

// A name the subquery's own FROM does not declare is read off the row of the enclosing query. Over
// `t` holding (1, 'orig1'), (2, 'orig2'), (3, 'orig3') and `u` holding (100, 1), (200, 2), (300, 7),
// sqlite3 3.51 leaves `UPDATE t SET Name = (SELECT uid FROM u WHERE TId = Id)` with 100,200,NULL,
// answers `SELECT Name FROM t WHERE EXISTS (SELECT 1 FROM u WHERE TId = Id)` with orig1,orig2 and
// `SELECT (SELECT uid FROM u WHERE TId = Id) FROM t` with 100,200,NULL. The code generated before
// named `&U::Id`, which `U` does not declare, and did not compile.
TEST_CASE("runtime: a correlated name the subquery's FROM does not declare reads the enclosing row") {
    const std::string schema(correlatedSchema);
    const std::string update =
        generateLastOfBatch(schema + "UPDATE t SET Name = (SELECT uid FROM u WHERE TId = Id);").code;
    const std::string exists =
        generateLastOfBatch(schema + "SELECT Name FROM t WHERE EXISTS (SELECT 1 FROM u WHERE TId = Id);").code;
    const std::string scalar = generateLastOfBatch(schema + "SELECT (SELECT uid FROM u WHERE TId = Id) FROM t;").code;
    REQUIRE(update ==
            "storage.update_all(set(c(&T::Name) = select(&U::uid, from<U>(), where(c(&U::TId) == &T::Id))));");
    REQUIRE(exists == "auto rows = storage.select(&T::Name, from<T>(), where(exists(select(1, from<U>(), "
                      "where(c(&U::TId) == &T::Id)))));");
    REQUIRE(scalar == "auto rows = storage.select(select(&U::uid, from<U>(), where(c(&U::TId) == &T::Id)), "
                      "from<T>());");
    REQUIRE(correlatedRowValues({exists, scalar}) == std::vector<std::string>{"orig1,orig2", "100,200,NULL"});
    REQUIRE(correlatedRowValues({update + " auto rows = storage.select(&T::Name, order_by(&T::Id));"}) ==
            std::vector<std::string>{"100,200,NULL"});
}

// A subquery's own result alias answers for a name its FROM does not declare before the enclosing
// row does, outside the result list. Over the same rows sqlite3 3.51 answers
// `SELECT (SELECT uid AS Id FROM u WHERE Id > 150) FROM t` with 200,200,200 and
// `SELECT (SELECT uid AS Id FROM u ORDER BY Id DESC) FROM t` with 300,300,300. Read as the
// enclosing `t.Id`, the two compiled and came back as NULL,NULL,NULL and 100,100,100.
TEST_CASE("runtime: a subquery's own result alias answers for a name before the enclosing row") {
    const std::string schema(correlatedSchema);
    const std::string where =
        generateLastOfBatch(schema + "SELECT (SELECT uid AS Id FROM u WHERE Id > 150) FROM t;").code;
    const std::string orderBy =
        generateLastOfBatch(schema + "SELECT (SELECT uid AS Id FROM u ORDER BY Id DESC) FROM t;").code;
    REQUIRE(where == "auto rows = storage.select(select(&U::uid, where(c(&U::uid) > 150)), from<T>());");
    REQUIRE(orderBy == "auto rows = storage.select(select(&U::uid, order_by(&U::uid).desc()), from<T>());");
    REQUIRE(correlatedRowValues({where, orderBy}) == std::vector<std::string>{"200,200,200", "300,300,300"});
}

// A BLOB among the arguments makes the generated type `std::vector<char>` rather than
// `std::string`: sqlite_orm reads a `std::string` through `sqlite3_column_text`, which stops at
// the first NUL byte a BLOB holds, and x'004100' would have come back as the empty text. Every
// value is what sqlite3 3.51 answers for the generated SQL.
TEST_CASE("runtime: a call typed by the common type of its arguments reads a BLOB back whole") {
    const std::vector<std::string> statements{
        generate("SELECT coalesce(x'004100', 1);"),
        generate("SELECT ifnull(x'004100', 1);"),
        generate("SELECT coalesce(NULL, x'004100');"),
        generate("SELECT iif(0, x'004100', 65);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(coalesce<std::vector<char>>(std::vector<char>{'\\x00', '\\x41', "
                "'\\x00'}, 1));",
                "auto rows = storage.select(ifnull<std::vector<char>>(std::vector<char>{'\\x00', '\\x41', "
                "'\\x00'}, 1));",
                "auto rows = storage.select(coalesce<std::vector<char>>(nullptr, "
                "std::vector<char>{'\\x00', '\\x41', '\\x00'}));",
                "auto rows = storage.select(iif<std::vector<char>>(0, std::vector<char>{'\\x00', '\\x41', "
                "'\\x00'}, 65));",
            });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"x'004100'", "x'004100'", "x'004100'", "x'3635'"});
}

// sqlite_orm's `json_extract` and `json_quote` take the type the row is read back into as a
// template argument with no default, so the code generated for a JSON arrow and for the two calls
// only compiles once it names one — before this, every statement here failed to compile with
// `no matching function for call to 'json_extract(std::string User::*, const char [4])'`. The
// generated type is `std::string`, which reads back a value of any storage class as its text.
// Every value below is what sqlite3 3.51 answers for the generated SQL, run over the same row.
// The `->` rows are the two the generated code answers differently from the operator that was
// written, which is what the `->` warning reports: sqlite3 answers `"txt"` for `a -> '$.s'` and
// `true` for `a -> '$.t'`, since `->` answers the JSON text of the value where JSON_EXTRACT
// answers the value itself.
TEST_CASE("runtime: a JSON_EXTRACT result column reads the value at the path back as text") {
    const std::vector<std::string> statements{
        generate("SELECT a ->> '$.n';"),
        generate("SELECT a ->> '$.s';"),
        generate("SELECT a -> '$.s';"),
        generate("SELECT a -> '$.t';"),
        generate("SELECT a ->> '$.zz';"),
        generate("SELECT a ->> '$.z';"),
        generate("SELECT json_extract(a, '$.n');"),
        generate("SELECT json_extract(a, '$.n', '$.s');"),
        generate("SELECT json_quote(a -> '$.s');"),
        generate("SELECT a ->> 'n';"),
        generate("SELECT a -> 'n';"),
        generate("SELECT a ->> 'a.b';"),
        generate("SELECT a ->> 'zz';"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.n\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.s\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.s\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.t\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.zz\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.z\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.n\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.n\", \"$.s\")));",
                "auto rows = storage.select(json_quote<std::string>(json_extract<std::string>(&User::a, \"$.s\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.n\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.n\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.\\\"a.b\\\"\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$.zz\")));",
            });
    REQUIRE(selectedValues(statements, "std::string", R"CPP(R"({"n":42,"s":"txt","t":true,"z":null,"a.b":7})")CPP") ==
            std::vector<std::string>{"42",
                                     "txt",
                                     "txt",
                                     "1",
                                     "NULL",
                                     "NULL",
                                     "42",
                                     "[42,\"txt\"]",
                                     "\"txt\"",
                                     "42",
                                     "42",
                                     "7",
                                     "NULL"});
}

// `||`, `->` and `->>` share one left-associative precedence level, so the arrow reads the whole
// concatenation to its left rather than its last operand — the seam between the result type named
// here and the grouping the parser builds. `a || ''` is the JSON document itself, so sqlite3 3.51
// answers 42 to `a || '' ->> '$.n'` over the row below, and the `->` row is the one the generated
// call answers without the quotes the operator keeps: sqlite3 answers `"txt"` for `a || '' -> '$.s'`.
// The mirror form, a concatenation over an arrow (`a ->> '$.n' || 'x'`), is pinned by the string
// test alone: `operator||` over a builtin function call is a form only the C++20 branch of the
// sqlite_orm header declares, and the legacy branch every compiler without consteval takes — Apple
// clang among them — rejects it. That hole belongs to `||`, not to the result type named here, so
// building it in this probe would only turn one platform red.
TEST_CASE("runtime: a JSON arrow over a concatenation reads the value the whole of it holds") {
    const std::vector<std::string> statements{
        generate("SELECT a || '' ->> '$.n';"),
        generate("SELECT a || '' -> '$.s';"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(json_extract<std::string>(c(&User::a) || \"\", \"$.n\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(c(&User::a) || \"\", \"$.s\")));",
            });
    REQUIRE(selectedValues(statements, "std::string", R"CPP(R"({"n":42,"s":"txt"})")CPP") ==
            std::vector<std::string>{"42", "txt"});
}

// The path an arrow is written with is the abbreviated one SQLite expands, and an array index is
// the form of it a `$` path never reaches: `json_extract(X, 1)` is the error `bad JSON path` where
// `X ->> 1` is the second element. Every value below is what sqlite3 3.51 answers for the row.
TEST_CASE("runtime: a JSON arrow reads back the array index it is written with") {
    const std::vector<std::string> statements{
        generate("SELECT a ->> 1;"),
        generate("SELECT a ->> -1;"),
        generate("SELECT a ->> '[1]';"),
        generate("SELECT a ->> 0;"),
        generate("SELECT a ->> 9;"),
        generate("SELECT a -> 1;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$[1]\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$[#-1]\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$[1]\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$[0]\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$[9]\")));",
                "auto rows = storage.select(as_optional(json_extract<std::string>(&User::a, \"$[1]\")));",
            });
    REQUIRE(selectedValues(statements, "std::string", R"CPP(R"([10,20,30])")CPP") ==
            std::vector<std::string>{"20", "30", "20", "10", "NULL", "20"});
}

// sqlite_orm types a `select_t` as the column list it carries, so the `double` of the division in
// `(SELECT 1 / 0)` is what the outer row is read back through, and the NULL sqlite3 3.51 answers
// reached the caller as 0. `as_optional` around the subquery leaves its SQL untouched — both
// values below are what sqlite3 3.51 answers for the row. The last two statements are the forms
// the widening leaves alone: `max(...)` is already a `std::unique_ptr`, and a subquery over a
// column carries the field's own type.
TEST_CASE("runtime: a scalar subquery result column reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT (SELECT 1 / 0);"),
        generate("SELECT (SELECT 0 * (1e300 * 1e300));"),
        generate("SELECT (SELECT (SELECT 1 / 0));"),
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT (SELECT a + 1 FROM user) FROM user;").code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER); SELECT (SELECT max(a) FROM user) FROM user;").code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(select(c(1) / 0)));",
                              "auto rows = storage.select(as_optional(select(c(0) * (c(1e300) * 1e300))));",
                              "auto rows = storage.select(as_optional(select(select(c(1) / 0))));",
                              "auto rows = storage.select(as_optional(select(c(&User::a) + 1)), from<User>());",
                              "auto rows = storage.select(select(max(&User::a)), from<User>());",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "8", "7"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL"});
}

// SQLite reads a scalar subquery that answers no row as NULL, and sqlite_orm types the subquery as
// its result column — the `int` of a NOT NULL field, the `int` of a constant — so that NULL reached
// the caller as 0. Every value below is what sqlite3 3.51 answers over `users(a INTEGER NOT NULL)`
// holding the one row 7; the last statement is an aggregate query, which answers one row however
// many it reads, and keeps its plain type.
TEST_CASE("runtime: a scalar subquery over no row reads the NULL back") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT (SELECT a FROM user WHERE a < 0) FROM user;")
            .code,
        generateLastOfBatch("CREATE TABLE user(a INTEGER NOT NULL); SELECT (SELECT a FROM user WHERE a > 0) FROM user;")
            .code,
        generate("SELECT (SELECT 1 WHERE 0);"),
        generate("SELECT (SELECT 1 LIMIT 0);"),
        generateLastOfBatch(
            "CREATE TABLE user(a INTEGER NOT NULL); SELECT (SELECT count(*) FROM user WHERE a < 0) FROM user;")
            .code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(select(&User::a, where(c(&User::a) < 0))), from<User>());",
                "auto rows = storage.select(as_optional(select(&User::a, where(c(&User::a) > 0))), from<User>());",
                "auto rows = storage.select(as_optional(select(1, where(0))));",
                "auto rows = storage.select(as_optional(select(1, limit(0))));",
                "auto rows = storage.select(select(count<User>(), where(c(&User::a) < 0)), from<User>());",
            });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"NULL", "7", "NULL", "NULL", "0"});
}

// sqlite_orm types `case_<R>` as R, and the inference that picks R — the type of the first
// branch's result — never names a nullable type, so a CASE that answers NULL reached the caller as
// 0. Both NULLs a CASE has are run here: a branch result that is one, and no branch matching with
// no ELSE written. Expected rows checked against sqlite3 3.51 over `users(a INTEGER)` holding one
// row, NULL first and 7 second; on master the first five columns are generated without the
// `as_optional` around them, and every NULL below reaches the caller as 0 there.
TEST_CASE("runtime: a CASE result column that can be NULL reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN 1 THEN NULL ELSE 0 END;"),
        generate("SELECT CASE WHEN 1 THEN NULL END;"),
        generate("SELECT CASE WHEN 0 THEN 1 END;"),
        generate("SELECT CASE WHEN 1 THEN a ELSE 0 END;"),
        generate("SELECT CASE a WHEN 7 THEN 1 END;"),
        generate("SELECT CASE WHEN 1 THEN 2 ELSE 3 END;"),
        generate("SELECT CASE WHEN a THEN 4 ELSE 5 END;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(case_<int>().when(1, then(nullptr)).else_(0).end()));",
                "auto rows = storage.select(as_optional(case_<int>().when(1, then(nullptr)).end()));",
                "auto rows = storage.select(as_optional(case_<int>().when(0, then(1)).end()));",
                "auto rows = storage.select(as_optional(case_<int>().when(1, then(&User::a)).else_(0).end()));",
                "auto rows = storage.select(as_optional(case_<int>(&User::a).when(7, then(1)).end()));",
                "auto rows = storage.select(case_<int>().when(1, then(2)).else_(3).end());",
                "auto rows = storage.select(case_<int>().when(&User::a, then(4)).else_(5).end());",
            });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "2", "5"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "7", "1", "2", "4"});
}

// An ELSE NULL written out is the third NULL a CASE has (card 1867492510641686193): no branch
// matching lands on it, while a matching branch still answers with its own value. Expected rows
// checked against sqlite3 3.51 over `users(a INTEGER)` holding one row, NULL first and 7 second.
TEST_CASE("runtime: a CASE result column with ELSE NULL reads the NULL back") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN 0 THEN 1 ELSE NULL END;"),
        generate("SELECT CASE WHEN a THEN 1 ELSE NULL END;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(case_<int>().when(0, then(1)).else_(nullptr).end()));",
                "auto rows = storage.select(as_optional(case_<int>().when(&User::a, then(1)).else_(nullptr).end()));",
            });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"NULL", "1"});
}

// Code that names no recordset leaves sqlite_orm nothing to build a FROM out of, so the table was
// dropped and every statement below answered with a single row — code that compiles, runs and is
// silently wrong (card 1868386485619656482). Expected rows checked against sqlite3 3.51 over
// `users(a INTEGER)` holding 1, 2 and 3; on master each line reads back as its first value alone.
TEST_CASE("runtime: a select naming no recordset returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM users;"),
        generate("SELECT row_number() OVER () FROM users;"),
        generate("SELECT 'x' FROM users;"),
        generate("SELECT 1 FROM users LIMIT 2;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(1, from<Users>());",
                              "auto rows = storage.select(row_number().over(), from<Users>());",
                              "auto rows = storage.select(\"x\", from<Users>());",
                              "auto rows = storage.select(1, from<Users>(), limit(2));",
                          });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,1,1", "1,2,3", "x,x,x", "1,1"});
}

// A select statement's result is declared `auto rows = ...`, and a declared name is in scope in its
// own initializer, so a ROWS frame spelled `rows(...)` inside it named the variable and the whole
// statement failed with "use of 'rows' before deduction of 'auto'" (card 1869526477943342646).
// RANGE and GROUPS never met the name. Expected rows checked against sqlite3 3.51 over
// `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: a ROWS window frame compiles beside the result it is declared in") {
    const std::vector<std::string> statements{
        generate("SELECT row_number() OVER (ROWS BETWEEN 1 PRECEDING AND CURRENT ROW) FROM users;"),
        generate("SELECT count(*) OVER (ORDER BY a ROWS BETWEEN 1 PRECEDING AND CURRENT ROW) FROM users;"),
        generate("SELECT count(*) OVER (ORDER BY a ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING) FROM users;"),
        generate("SELECT count(*) OVER (ORDER BY a ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW "
                 "EXCLUDE CURRENT ROW) FROM users;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(row_number().over(sqlite_orm::rows(preceding(1), current_row())), "
                "from<Users>());",
                "auto rows = storage.select(count<Users>().over(order_by(&Users::a), sqlite_orm::rows(preceding(1), "
                "current_row())));",
                "auto rows = storage.select(count<Users>().over(order_by(&Users::a), sqlite_orm::rows(preceding(1), "
                "following(1))));",
                "auto rows = storage.select(count<Users>().over(order_by(&Users::a), "
                "sqlite_orm::rows(unbounded_preceding(), current_row()).exclude_current_row()));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,2,3", "1,2,2", "2,3,2", "0,1,2"});
}

// An aliased source names its columns through the alias, while a subquery over the same table
// names it plainly: two recordsets to sqlite_orm, and a FROM left implicit takes both in and
// multiplies the rows — three of each where SQLite answers with one (card 1868205961584313865).
// Expected rows checked against sqlite3 3.51 over `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: an aliased source with a subquery over its own table returns SQLite's rows") {
    const std::vector<std::string> statements{
        generate("SELECT a FROM users u WHERE a IN (SELECT a FROM users WHERE a > 1);"),
        generate("SELECT a FROM users u WHERE a > (SELECT MIN(a) FROM users);"),
        generate("SELECT a FROM users u WHERE EXISTS (SELECT 1 FROM users WHERE users.a > 2);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), from<alias_a<Users>>(), "
                "where(in(alias_column<alias_a<Users>>(&Users::a), select(&Users::a, where(c(&Users::a) > 1)))));",
                "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), from<alias_a<Users>>(), "
                "where(c(alias_column<alias_a<Users>>(&Users::a)) > select(min(&Users::a))));",
                "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), from<alias_a<Users>>(), "
                "where(exists(select(1, where(c(&Users::a) > 2)))));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"2,3", "2,3", "1,2,3"});
}

// A column of a table alias in the driving SELECT of a CTE is an unnamed expression to sqlite_orm,
// which numbers the CTE column, so the outer `column<cte_0>(&Users::a)` compiled and threw
// "Column not found" in every WITH style (card 495). Expected rows checked against sqlite3 3.51
// over `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: a CTE column read through a table alias returns SQLite's rows") {
    constexpr std::string_view throughAlias =
        "WITH c AS (SELECT u.a FROM users u) SELECT u.a FROM users u WHERE u.a IN (SELECT a FROM c);";
    CodeGenPolicy cpp20;
    cpp20.chosenAlternativeValueByCategory["with_cte_style"] = "cpp20_monikers";
    CodeGenPolicy legacy;
    legacy.chosenAlternativeValueByCategory["with_cte_style"] = "legacy_colalias";
    const std::vector<std::string> statements{
        generate(throughAlias),
        generateWithPolicySuppressWithCteDp(throughAlias, cpp20).code,
        generateWithPolicySuppressWithCteDp(throughAlias, legacy).code,
        generate("WITH c AS (SELECT a FROM users u WHERE a > 1) SELECT a FROM c;"),
        generate("WITH c AS (SELECT u.a FROM users u UNION SELECT 5) SELECT a FROM c;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&Users::a).as(select(alias_column<alias_a<Users>>(&Users::a))), "
                "select(alias_column<alias_a<Users>>(&Users::a), from<alias_a<Users>>(), "
                "where(in(alias_column<alias_a<Users>>(&Users::a), select(column<cte_0>(&Users::a))))));",
                "using namespace sqlite_orm::literals;\n"
                "constexpr orm_cte_moniker auto c_cte = \"c\"_cte;\n"
                "constexpr orm_table_alias auto u = \"u\"_alias.for_<Users>();\n"
                "auto rows = storage.with(c_cte(&Users::a).as(select(u->*&Users::a)), select(u->*&Users::a, "
                "from<u>(), where(in(u->*&Users::a, select(c_cte->*&Users::a)))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&Users::a).as(select(alias_column<alias_a<Users>>(&Users::a))), "
                "select(alias_column<alias_a<Users>>(&Users::a), from<alias_a<Users>>(), "
                "where(in(alias_column<alias_a<Users>>(&Users::a), select(column<cte_0>(&Users::a))))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&Users::a).as(select(alias_column<alias_a<Users>>(&Users::a), "
                "where(c(alias_column<alias_a<Users>>(&Users::a)) > 1))), select(column<cte_0>(&Users::a)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&Users::a).as(union_(select(alias_column<alias_a<Users>>(&Users::"
                "a)), select(5))), select(column<cte_0>(&Users::a)));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,2,3", "1,2,3", "1,2,3", "2,3", "1,2,3,5"});
}

// An `AS` name of a CTE column declares no member, so the outer reference to it named `&T::cid`, a
// member `T` does not declare, and the statement did not compile (card 474). Over `correlatedSchema`
// sqlite3 3.45 answers the statements below with 100,200 / 2,3 / 1,2,3 / orig1,orig3.
TEST_CASE("runtime: a CTE column named by AS returns SQLite's rows") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (SELECT Id AS cid FROM t) SELECT uid FROM c INNER JOIN u ON u.TId = "
                                     "c.cid;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT Id AS Name, Name AS Id FROM t) SELECT Name FROM c WHERE Id > "
                                     "'orig1';")
            .code,
        generateLastOfBatch(schema + "WITH RECURSIVE c AS (SELECT Id AS n FROM t WHERE Id = 1 UNION ALL SELECT n + 1 "
                                     "FROM c WHERE n < 3) SELECT n FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT x.Name AS nm FROM t x) SELECT c.nm FROM c WHERE c.nm <> "
                                     "'orig2';")
            .code,
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(&T::Id)), select(&U::uid, "
            "inner_join<U>(on(c(&U::TId) == column<cte_0>(&T::Id)))));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>().as(select(columns(&T::Id, &T::Name))), "
            "select(column<cte_0>(&T::Id), where(column<cte_0>(&T::Name) > \"orig1\")));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with_recursive(cte<cte_0>().as(union_all(select(&T::Id, where(c(&T::Id) == 1)), "
            "select(column<cte_0>(&T::Id) + 1, where(column<cte_0>(&T::Id) < 3)))), select(column<cte_0>(&T::Id)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&T::Name).as(select(alias_column<alias_a<T>>(&T::Name))), "
            "select(column<cte_0>(&T::Name), where(column<cte_0>(&T::Name) != \"orig2\")));",
        });
    REQUIRE(correlatedRowValues(statements) == std::vector<std::string>{"100,200", "2,3", "1,2,3", "orig1,orig3"});
}

// An expression a CTE names by `AS` is read through no member, so the outer reference to it named
// `&Users::m`, a member `Users` does not declare, and the statement did not compile (card 474); the
// CTE now declares its column list. sqlite3 3.51 answers 20,30 / 1,2,3 / 10,20,30 / 1,2,3 / 3,3,3 / 4,4,4.
TEST_CASE("runtime: a CTE column naming an expression by AS returns SQLite's rows") {
    const std::vector<std::string> statements{
        generate("WITH c AS (SELECT a * 10 AS m, a AS k FROM users) SELECT m FROM c WHERE k > 1;"),
        generate("WITH c AS (SELECT a + 0 AS k FROM users) SELECT k FROM c;"),
        generate("WITH c AS (SELECT a * 10 AS m, a + 1 FROM users) SELECT m FROM c;"),
        generate("WITH RECURSIVE c AS (SELECT 1 AS n UNION ALL SELECT n + 1 FROM c WHERE n < 3) SELECT n FROM c;"),
        generate("WITH c(y) AS (SELECT abs((SELECT max(a) FROM users)) FROM users) SELECT y FROM c;"),
        generate("WITH c(y) AS (SELECT (SELECT max(a) FROM users) + 1 FROM users) SELECT y FROM c;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__m = colalias_a{};\n"
                "constexpr auto c__k = colalias_b{};\n"
                "auto rows = storage.with(cte<cte_0>(\"m\", \"k\").as(select(columns(c(&Users::a) * 10 >>= c__m, "
                "&Users::a >>= c__k))), select(column<cte_0>(c__m), where(column<cte_0>(c__k) > 1)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__k = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"k\").as(select(c(&Users::a) + 0 >>= c__k)), "
                "select(column<cte_0>(c__k)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__m = colalias_a{};\n"
                "constexpr auto c__a___1 = colalias_b{};\n"
                "auto rows = storage.with(cte<cte_0>(\"m\", \"a + 1\").as(select(columns(c(&Users::a) * 10 >>= "
                "c__m, c(&Users::a) + 1 >>= c__a___1))), select(column<cte_0>(c__m)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__n = colalias_a{};\n"
                "auto rows = storage.with_recursive(cte<cte_0>(\"n\").as(union_all(select(1 >>= c__n), "
                "select(column<cte_0>(c__n) + 1, where(column<cte_0>(c__n) < 3)))), select(column<cte_0>(c__n)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__y = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"y\").as(select(sqlite_orm::abs(select(max(&Users::a))) >>= "
                "c__y, from<Users>())), select(column<cte_0>(c__y)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__y = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"y\").as(select(c(select(max(&Users::a))) + 1 >>= c__y, "
                "from<Users>())), select(as_optional(column<cte_0>(c__y))));",
            });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"20,30", "1,2,3", "10,20,30", "1,2,3", "3,3,3", "4,4,4"});
}

// A FROM reading one CTE under several names reads each aliased source through an alias of its own,
// `alias_a<cte_0>`. All of them were the one plain CTE before, so the ON and the WHERE compared a
// row with itself and the selects answered other rows than SQLite (card 627). sqlite3 3.51 answers
// 20,30,30 / 2,3 / 27 / 3 / 1,2 / 1 / 1,2,3 / 1,2,3 over `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: a FROM reading one CTE under several names returns SQLite's rows") {
    const std::vector<std::string> statements{
        generate("WITH c AS (SELECT a * 10 AS m FROM users) SELECT y.m FROM c AS x JOIN c AS y ON x.m < y.m ORDER BY "
                 "y.m;"),
        generate("WITH c AS (SELECT a FROM users) SELECT x.a FROM c AS x, c AS y WHERE x.a = y.a + 1 ORDER BY x.a;"),
        generate("WITH c AS (SELECT a FROM users) SELECT count(*) FROM c, c AS y, c AS z;"),
        generate("WITH c AS (SELECT a FROM users) SELECT x.a FROM c x LEFT JOIN c y ON x.a + 1 = y.a WHERE y.a IS "
                 "NULL;"),
        generate("WITH c AS (SELECT a FROM users) SELECT a FROM users WHERE a IN (SELECT x.a FROM c x, c y WHERE x.a "
                 "< y.a);"),
        generate("WITH c AS (SELECT a FROM users) SELECT x.a FROM c x JOIN c y ON x.a < y.a WHERE EXISTS (SELECT 1 "
                 "FROM c AS z WHERE z.a > y.a) ORDER BY x.a;"),
        generate("WITH c AS (SELECT a FROM users) SELECT a FROM c x JOIN c y USING (a) ORDER BY a;"),
        generate("WITH c AS (SELECT a FROM users) SELECT a FROM c x NATURAL JOIN c y ORDER BY a;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__m = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"m\").as(select(c(&Users::a) * 10 >>= c__m)), "
                "select(alias_column<alias_b<cte_0>>(c__m), from<alias_a<cte_0>>(), "
                "join<alias_b<cte_0>>(on(alias_column<alias_a<cte_0>>(c__m) "
                "< alias_column<alias_b<cte_0>>(c__m))), order_by(alias_column<alias_b<cte_0>>(c__m))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), "
                "select(alias_column<alias_a<cte_0>>(&Users::a), where(alias_column<alias_a<cte_0>>(&Users::a) == "
                "alias_column<alias_b<cte_0>>(&Users::a) + 1), order_by(alias_column<alias_a<cte_0>>(&Users::a))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), select(count<cte_0>(), "
                "from<cte_0, alias_a<cte_0>, alias_b<cte_0>>()));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), "
                "select(alias_column<alias_a<cte_0>>(&Users::a), from<alias_a<cte_0>>(), "
                "left_join<alias_b<cte_0>>(on(alias_column<alias_a<"
                "cte_0>>(&Users::a) + 1 == alias_column<alias_b<cte_0>>(&Users::a))), "
                "where(is_null(alias_column<alias_b<cte_0>>(&Users::a)))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), select(&Users::a, from<Users>(), "
                "where(in(&Users::a, select(alias_column<alias_a<cte_0>>(&Users::a), where(alias_column<alias_a<"
                "cte_0>>(&Users::a) < alias_column<alias_b<cte_0>>(&Users::a)))))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), "
                "select(alias_column<alias_a<cte_0>>(&Users::a), from<alias_a<cte_0>>(), "
                "join<alias_b<cte_0>>(on(alias_column<alias_a<cte_0>>(&Users::a) < alias_column<alias_b<cte_0>>(&"
                "Users::a))), where(exists(select(1, from<cte_0>(), where(column<cte_0>(&Users::a) > "
                "alias_column<alias_b<cte_0>>(&Users::a))))), order_by(alias_column<alias_a<cte_0>>(&Users::a))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), "
                "select(alias_column<alias_a<cte_0>>(&Users::a), from<alias_a<cte_0>>(), "
                "join<alias_b<cte_0>>(using_(column<cte_0>(&Users::a))), "
                "order_by(alias_column<alias_a<cte_0>>(&Users::a))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), "
                "select(alias_column<alias_a<cte_0>>(&Users::a), from<alias_a<cte_0>>(), "
                "natural_join<alias_b<cte_0>>(), order_by(alias_column<alias_a<cte_0>>(&Users::a))));",
            });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"20,30,30", "2,3", "27", "3", "1,2", "1", "1,2,3", "1,2,3"});
}

// A column qualified with the alias a FROM reads a CTE under came out a member of the CTE typedef,
// `&cte_0::nm`, and the statement did not compile (card 615). Over `correlatedSchema` sqlite3 3.51
// answers the statements below with ORIG1,ORIG3 / 100,200 / 100,200,300 / orig2,orig3.
TEST_CASE("runtime: a CTE column qualified with the alias of its source returns SQLite's rows") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (SELECT upper(Name) AS nm FROM t) SELECT x.nm FROM c AS x WHERE x.nm "
                                     "<> 'ORIG2';")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT Id + 0 AS k FROM t) SELECT u.uid FROM c AS x JOIN u ON u.TId "
                                     "= x.k;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT Id * 100 AS k FROM t) SELECT x.k FROM c AS x WHERE EXISTS "
                                     "(SELECT 1 FROM u WHERE u.uid = x.k);")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT Name FROM t) SELECT x.Name FROM c x WHERE x.Name > 'orig1';")
            .code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__nm = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"nm\").as(select(upper(&T::Name) >>= c__nm)), "
                "select(as_optional(column<cte_0>(c__nm)), where(column<cte_0>(c__nm) != \"ORIG2\")));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__k = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"k\").as(select(c(&T::Id) + 0 >>= c__k)), select(&U::uid, "
                "join<U>(on(c(&U::TId) == column<cte_0>(c__k)))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__k = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"k\").as(select(c(&T::Id) * 100 >>= c__k)), "
                "select(column<cte_0>(c__k), from<cte_0>(), where(exists(select(1, from<U>(), where(c(&U::uid) == "
                "column<cte_0>(c__k)))))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&T::Name)), select(column<cte_0>(&T::Name), "
                "where(column<cte_0>(&T::Name) > \"orig1\")));",
            });
    REQUIRE(correlatedRowValues(statements) ==
            std::vector<std::string>{"ORIG1,ORIG3", "100,200", "100,200,300", "orig2,orig3"});
}

// A star over a table alias in the driving SELECT of a CTE was `asterisk<alias_a<T>>()`, which
// sqlite_orm does not compile there: it reads the columns of a CTE back with
// `extract_colref_expressions`, and its `asterisk_t` overload looks the alias up with `pick_table`
// (card 640). The star stands for the columns it reads, each `alias_column<alias_a<T>>(&T::col)`:
// `x.*` alone, next to another column (before and after it), beside the plain table read again,
// a bare `*` read through the alias, a recursive CTE whose second arm keeps its star (sqlite_orm
// reads the columns off the driving select only), and under a column list. Expected rows checked
// against sqlite3 over the same rows.
TEST_CASE("runtime: a star over a table alias in a CTE returns SQLite's rows") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (SELECT x.* FROM t AS x) SELECT Name FROM c WHERE Id > 1;").code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT x.*, y.uid FROM t AS x JOIN u AS y ON y.TId = x.Id) SELECT uid FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT x.* FROM t AS x JOIN t ON t.Id = x.Id + 1) SELECT Name FROM c;")
            .code,
        generateLastOfBatch(
            schema +
            "WITH c AS (SELECT * FROM t AS x WHERE EXISTS (SELECT 1 FROM t WHERE t.Id = x.Id + 1)) SELECT Name FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH RECURSIVE c AS (SELECT x.* FROM t AS x WHERE x.Id = 1 UNION ALL SELECT p.* "
                                     "FROM t AS p JOIN c ON p.Id = c.Id + 1) SELECT Name FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH c(a, b) AS (SELECT x.* FROM t AS x) SELECT b FROM c WHERE a < 3;").code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT y.uid, x.* FROM u AS y JOIN t AS x ON x.Id = y.TId) SELECT Name FROM c;")
            .code,
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&T::Id, &T::Name).as(select(columns(alias_column<alias_a<T>>(&T::Id), "
            "alias_column<alias_a<T>>(&T::Name)))), select(column<cte_0>(&T::Name), where(column<cte_0>(&T::Id) > "
            "1)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&T::Id, &T::Name, "
            "&U::uid).as(select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
            "alias_column<alias_b<U>>(&U::uid)), join<alias_b<U>>(on(alias_column<alias_b<U>>(&U::TId) == "
            "alias_column<alias_a<T>>(&T::Id))))), select(column<cte_0>(&U::uid)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&T::Id, &T::Name).as(select(columns(alias_column<alias_a<T>>(&T::Id), "
            "alias_column<alias_a<T>>(&T::Name)), join<T>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)))), "
            "select(column<cte_0>(&T::Name)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&T::Id, &T::Name).as(select(columns(alias_column<alias_a<T>>(&T::Id), "
            "alias_column<alias_a<T>>(&T::Name)), from<alias_a<T>>(), where(exists(select(1, from<T>(), "
            "where(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)))))), select(column<cte_0>(&T::Name)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with_recursive(cte<cte_0>(&T::Id, "
            "&T::Name).as(union_all(select(columns(alias_column<alias_a<T>>(&T::Id), "
            "alias_column<alias_a<T>>(&T::Name)), where(alias_column<alias_a<T>>(&T::Id) == 1)), "
            "select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name)), "
            "join<cte_0>(on(alias_column<alias_a<T>>(&T::Id) == column<cte_0>(&T::Id) + 1))))), "
            "select(column<cte_0>(&T::Name)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__a = colalias_a{};\n"
            "constexpr auto c__b = colalias_b{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\", \"b\").as(select(columns(alias_column<alias_a<T>>(&T::Id) >>= "
            "c__a, alias_column<alias_a<T>>(&T::Name) >>= c__b))), select(column<cte_0>(c__b), "
            "where(column<cte_0>(c__a) < 3)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "auto rows = storage.with(cte<cte_0>(&U::uid, &T::Id, "
            "&T::Name).as(select(columns(alias_column<alias_a<U>>(&U::uid), alias_column<alias_b<T>>(&T::Id), "
            "alias_column<alias_b<T>>(&T::Name)), join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == "
            "alias_column<alias_a<U>>(&U::TId))))), select(column<cte_0>(&T::Name)));",
        });
    REQUIRE(correlatedRowValues(statements) == std::vector<std::string>{"orig2,orig3",
                                                                        "100,200",
                                                                        "orig1,orig2",
                                                                        "orig1,orig2",
                                                                        "orig1,orig2,orig3",
                                                                        "orig1,orig2",
                                                                        "orig1,orig2"});
}

// A DISTINCT in the driving SELECT of a CTE: sqlite_orm reads the columns of a CTE back with
// `extract_colref_expressions`, which has no overload for a `distinct_t`, and its column names with
// a collector that leaves a column under DISTINCT unnamed (card 644). One unaliased column is named
// by the member the CTE is given — a column of the table, one read through an alias, the driving arm
// of a compound, a column of another CTE (card 655) — and an expression keeps its numeric alias. The
// cross join repeats every name three times, so the rows show the DISTINCT
// held. Expected rows checked against sqlite3 over the same rows.
TEST_CASE("runtime: a DISTINCT over one column in the driving SELECT of a CTE returns SQLite's rows") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (SELECT DISTINCT Name FROM t, u) SELECT Name FROM c ORDER BY Name;")
            .code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT DISTINCT x.Name FROM t AS x, u) SELECT Name FROM c ORDER BY Name;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT DISTINCT TId % 2 FROM u) SELECT * FROM c;").code,
        generateLastOfBatch(schema + "WITH c AS (SELECT DISTINCT Name FROM t, u UNION ALL SELECT Name FROM t WHERE "
                                     "Id = 1) SELECT Name FROM c ORDER BY Name;")
            .code,
        generateLastOfBatch(
            schema +
            "WITH d AS (SELECT Name FROM t, u), c AS (SELECT DISTINCT Name FROM d) SELECT * FROM c ORDER BY 1;")
            .code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&T::Name).as(select(distinct(&T::Name), cross_join<U>())), "
                "select(column<cte_0>(&T::Name), order_by(column<cte_0>(&T::Name))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&T::Name).as(select(distinct(alias_column<alias_a<T>>(&T::Name)), "
                "from<alias_a<T>, U>())), select(column<cte_0>(&T::Name), order_by(column<cte_0>(&T::Name))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(distinct(c(&U::TId) % 2))), "
                "select(asterisk<cte_0>()));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&T::Name).as(union_all(select(distinct(&T::Name), "
                "cross_join<U>()), select(&T::Name, where(c(&T::Id) == 1)))), select(column<cte_0>(&T::Name), "
                "order_by(column<cte_0>(&T::Name))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "using cte_1 = decltype(2_ctealias);\n"
                "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(&T::Name, cross_join<U>())), "
                "cte<cte_1>(&T::Name).as(select(distinct(column<cte_0>(&T::Name))))), select(asterisk<cte_1>(), "
                "order_by(1)));",
            });
    REQUIRE(correlatedRowValues(statements) == std::vector<std::string>{"orig1,orig2,orig3",
                                                                        "orig1,orig2,orig3",
                                                                        "1,0",
                                                                        "orig1,orig1,orig2,orig3",
                                                                        "orig1,orig2,orig3"});
}

// A bare `*` read through an alias in the driving SELECT of a CTE stands for the columns SQLite
// expands it to: a source joined `USING (…)` leaves out the columns it names, a NATURAL one the
// columns it shares with the sources before it (card 640). Spelled out source by source it read
// both copies, and the CTE came back with more columns than SQLite's; the column lists below
// make SQLite refuse such a body. A NATURAL join of the table an alias reads lost the FROM
// sqlite_orm infers, with or without a CTE, so the FROM is written out. Expected rows checked
// against sqlite3 over the same rows.
TEST_CASE("runtime: a bare star over USING or NATURAL in a CTE returns SQLite's columns") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c(a, b, d) AS (SELECT * FROM t AS x JOIN t USING(Id)) SELECT d FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH c(a, b) AS (SELECT * FROM t AS x NATURAL JOIN t) SELECT b FROM c;").code,
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM t AS x JOIN t USING(Id)) SELECT Id FROM c WHERE Id > 1;")
            .code,
        generateLastOfBatch(schema + "WITH c(a, b, d, e, f, g) AS (SELECT * FROM t AS x JOIN t ON t.Id = x.Id + 1 "
                                     "NATURAL JOIN u) SELECT e FROM c;")
            .code,
        generateLastOfBatch(schema + "SELECT x.Name FROM t AS x NATURAL JOIN t WHERE x.Id > 1;").code,
        generateLastOfBatch(schema + "SELECT x.Name FROM t AS x NATURAL JOIN t AS y;").code,
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__a = colalias_a{};\n"
            "constexpr auto c__b = colalias_b{};\n"
            "constexpr auto c__d = colalias_c{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\", \"b\", "
            "\"d\").as(select(columns(alias_column<alias_a<T>>(&T::Id) "
            ">>= c__a, alias_column<alias_a<T>>(&T::Name) >>= c__b, &T::Name >>= c__d), "
            "join<T>(using_(&T::Id)))), select(column<cte_0>(c__d)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__a = colalias_a{};\n"
            "constexpr auto c__b = colalias_b{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\", \"b\").as(select(columns(alias_column<alias_a<T>>(&T::Id) >>= "
            "c__a, alias_column<alias_a<T>>(&T::Name) >>= c__b), from<alias_a<T>>(), natural_join<T>())), "
            "select(column<cte_0>(c__b)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__id = colalias_a{};\n"
            "constexpr auto c__name = colalias_b{};\n"
            "constexpr auto c__name_1 = colalias_c{};\n"
            "auto rows = storage.with(cte<cte_0>(\"id\", \"name\", \"name:1\").as(select(columns("
            "alias_column<alias_a<T>>(&T::Id) >>= c__id, alias_column<alias_a<T>>(&T::Name) >>= c__name, &T::Name >>= "
            "c__name_1), join<T>(using_(&T::Id)))), select(column<cte_0>(c__id), where(column<cte_0>(c__id) > 1)));",
            "using namespace sqlite_orm::literals;\n"
            "using cte_0 = decltype(1_ctealias);\n"
            "constexpr auto c__a = colalias_a{};\n"
            "constexpr auto c__b = colalias_b{};\n"
            "constexpr auto c__d = colalias_c{};\n"
            "constexpr auto c__e = colalias_d{};\n"
            "constexpr auto c__f = colalias_e{};\n"
            "constexpr auto c__g = colalias_f{};\n"
            "auto rows = storage.with(cte<cte_0>(\"a\", \"b\", \"d\", \"e\", \"f\", "
            "\"g\").as(select(columns(alias_column<alias_a<T>>(&T::Id) >>= c__a, alias_column<alias_a<T>>(&T::Name) "
            ">>= c__b, &T::Id >>= c__d, &T::Name >>= c__e, &U::uid >>= c__f, &U::TId >>= c__g), "
            "join<T>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), natural_join<U>())), "
            "select(column<cte_0>(c__e)));",
            "auto rows = storage.select(alias_column<alias_a<T>>(&T::Name), from<alias_a<T>>(), natural_join<T>(), "
            "where(alias_column<alias_a<T>>(&T::Id) > 1));",
            "auto rows = storage.select(alias_column<alias_a<T>>(&T::Name), from<alias_a<T>>(), "
            "natural_join<alias_b<T>>());",
        });
    REQUIRE(correlatedRowValues(statements) == std::vector<std::string>{"orig1,orig2,orig3",
                                                                        "orig1,orig2,orig3",
                                                                        "2,3",
                                                                        "orig2,orig2,orig2,orig3,orig3,orig3",
                                                                        "orig2,orig3",
                                                                        "orig1,orig2,orig3"});
}

// A bare `*` over a join in the driving SELECT of a CTE stands for the columns of every source, as
// SQLite expands it (card 649): written `asterisk<T>()` of the leading source, the CTE had none of
// the columns of `u`, and a read of one did not compile. The column lists make SQLite refuse a
// body with fewer columns. Expected rows checked against sqlite3 over the same rows.
TEST_CASE("runtime: a bare star over a join in a CTE returns the columns of every source") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM t LEFT JOIN u ON u.TId = t.Id) SELECT uid FROM c;").code,
        generateLastOfBatch(schema + "WITH c(a, b, d, e) AS (SELECT * FROM t JOIN u ON u.TId = t.Id) SELECT e FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM t AS x LEFT JOIN u ON u.TId = x.Id) SELECT uid FROM c;")
            .code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT * FROM t, u WHERE u.TId = t.Id) SELECT uid FROM c ORDER BY uid;")
            .code,
        generateLastOfBatch(schema + "WITH c(a, b, d, e) AS (SELECT * FROM t NATURAL JOIN u) SELECT count(*) FROM c;")
            .code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(columns(&T::Id, &T::Name, &U::uid, &U::TId), "
                "left_join<U>(on(c(&U::TId) == &T::Id)))), select(column<cte_0>(&U::uid)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__a = colalias_a{};\n"
                "constexpr auto c__b = colalias_b{};\n"
                "constexpr auto c__d = colalias_c{};\n"
                "constexpr auto c__e = colalias_d{};\n"
                "auto rows = storage.with(cte<cte_0>(\"a\", \"b\", \"d\", \"e\").as(select(columns(&T::Id >>= c__a, "
                "&T::Name >>= c__b, &U::uid >>= c__d, &U::TId >>= c__e), join<U>(on(c(&U::TId) == &T::Id)))), "
                "select(column<cte_0>(c__e)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>(&T::Id, &T::Name, std::ignore, "
                "std::ignore).as(select(columns(alias_column<alias_a<T>>(&T::Id), alias_column<alias_a<T>>(&T::Name), "
                "&U::uid, &U::TId), left_join<U>(on(c(&U::TId) == alias_column<alias_a<T>>(&T::Id))))), "
                "select(column<cte_0>(&U::uid)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(columns(&T::Id, &T::Name, &U::uid, &U::TId), "
                "cross_join<U>(), where(c(&U::TId) == &T::Id))), select(column<cte_0>(&U::uid), "
                "order_by(column<cte_0>(&U::uid))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__a = colalias_a{};\n"
                "constexpr auto c__b = colalias_b{};\n"
                "constexpr auto c__d = colalias_c{};\n"
                "constexpr auto c__e = colalias_d{};\n"
                "auto rows = storage.with(cte<cte_0>(\"a\", \"b\", \"d\", \"e\").as(select(columns(&T::Id >>= c__a, "
                "&T::Name >>= c__b, &U::uid >>= c__d, &U::TId >>= c__e), natural_join<U>())), "
                "select(count<cte_0>()));",
            });
    REQUIRE(correlatedRowValues(statements) ==
            std::vector<std::string>{"100,200,NULL", "1,2", "100,200,NULL", "100,200", "9"});
}

// `users` and `orders` share `name`, so a USING or a NATURAL join merges it and the CTE reads one
// `name` where the source columns hold two (card 649). Every arm of a compound body spells its star
// out the way the driving SELECT does: an arm left with `asterisk<Users>()` gave the UNION fewer
// columns than the driving SELECT, and SQLite refused to prepare it. Expected rows checked against
// sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a bare star over a join merging a shared column in a CTE returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const std::string onJoin = "SELECT * FROM users JOIN orders ON orders.uid = users.id";
    const std::string usingJoin = "SELECT * FROM users LEFT JOIN orders USING(name)";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (" + usingJoin + ") SELECT * FROM c ORDER BY oid;").code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT * FROM users NATURAL JOIN orders) SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (" + onJoin + " UNION ALL " + onJoin +
                            ") SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (" + onJoin + " UNION " + onJoin + ") SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (" + usingJoin + " UNION ALL " + usingJoin +
                            " WHERE users.id = 1) SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT * FROM users AS x JOIN users USING(id) UNION ALL SELECT * "
                            "FROM users AS x JOIN users USING(id) WHERE x.id = 2) SELECT * FROM c ORDER BY id;")
            .code,
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string onColumns = "select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
                                  "&Orders::name, &Orders::amount), join<Orders>(on(c(&Orders::uid) == &Users::id)))";
    const std::string usingColumns = "select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, "
                                     "&Orders::uid, &Orders::amount), left_join<Orders>(using_(&Orders::name))";
    const std::string aliasColumns =
        "select(columns(alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
        "alias_column<alias_a<Users>>(&Users::tag), &Users::name, &Users::tag), join<Users>(using_(&Users::id))";
    const std::string byOid = "select(asterisk<cte_0>(), order_by(column<cte_0>(&Orders::oid))));";
    // SQLite names the second `name` column `name:1`, which the CTE declares as its column list (card 742).
    const std::string renamedPrefix = prefix + "constexpr auto c__id = colalias_a{};\n"
                                               "constexpr auto c__name = colalias_b{};\n"
                                               "constexpr auto c__tag = colalias_c{};\n"
                                               "constexpr auto c__oid = colalias_d{};\n"
                                               "constexpr auto c__uid = colalias_e{};\n"
                                               "constexpr auto c__name_1 = colalias_f{};\n"
                                               "constexpr auto c__amount = colalias_g{};\n";
    const std::string renamedCte = "cte<cte_0>(\"id\", \"name\", \"tag\", \"oid\", \"uid\", \"name:1\", \"amount\")";
    const std::string renamedOnColumns =
        "select(columns(&Users::id >>= c__id, &Users::name >>= c__name, &Users::tag >>= c__tag, &Orders::oid >>= "
        "c__oid, &Orders::uid >>= c__uid, &Orders::name >>= c__name_1, &Orders::amount >>= c__amount), "
        "join<Orders>(on(c(&Orders::uid) == &Users::id)))";
    const std::string renamedByOid = "select(asterisk<cte_0>(), order_by(column<cte_0>(c__oid))));";
    REQUIRE(
        statements ==
        std::vector<std::string>{
            prefix + "auto rows = storage.with(cte<cte_0>().as(" + usingColumns + ")), " + byOid,
            prefix +
                "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name, "
                "&Users::tag, &Orders::oid, &Orders::uid, &Orders::amount), natural_join<Orders>())), " +
                byOid,
            renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(union_all(" + renamedOnColumns + ", " +
                onColumns + ")), " + renamedByOid,
            renamedPrefix + "auto rows = storage.with(" + renamedCte + ".as(union_(" + renamedOnColumns + ", " +
                onColumns + ")), " + renamedByOid,
            prefix + "auto rows = storage.with(cte<cte_0>().as(union_all(" + usingColumns + "), " + usingColumns +
                ", where(c(&Users::id) == 1)))), " + byOid,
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
                aliasColumns +
                ", where(alias_column<alias_a<Users>>(&Users::id) == 2)))), select(asterisk<cte_0>(), "
                "order_by(column<cte_0>(c__id))));",
        });
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{
                "3|c|NULL|NULL|NULL|NULL,1|a|t1|10|1|5,2|b|t2|11|2|7,1|a|t1|12|1|9",
                "1|a|t1|10|1|5,2|b|t2|11|2|7,1|a|t1|12|1|9",
                "1|a|t1|10|1|a|5,1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9,1|a|t1|12|1|a|9",
                "1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9",
                "3|c|NULL|NULL|NULL|NULL,1|a|t1|10|1|5,1|a|t1|10|1|5,2|b|t2|11|2|7,1|a|t1|12|1|9,1|a|t1|12|1|9",
                "1|a|t1|a|t1,2|b|t2|b|t2,2|b|t2|b|t2,3|c|NULL|c|NULL",
            });
}

// A star over a table read by its name beside other result columns of a CTE is spelled out (card
// 660, generated code in codegen_tests_with.cpp): `asterisk<Users>(), asterisk<Orders>()` gave the
// CTE two columns where SQLite reads seven, and did not compile. `orders.*` alone over a join is
// spelled out too, so the main SELECT reads `oid` through `&Orders::oid`. Expected rows checked
// against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a table star beside other columns in a CTE returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const std::string onJoin = " FROM users JOIN orders ON orders.uid = users.id";
    const std::string both = "SELECT users.*, orders.*" + onJoin;
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (" + both + ") SELECT * FROM c ORDER BY oid;").code,
        generateLastOfBatch(schema + "WITH c AS (SELECT users.*, orders.amount" + onJoin +
                            ") SELECT * FROM c ORDER BY amount;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT orders.oid, users.*" + onJoin +
                            ") SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT users.*, 1 FROM users) SELECT * FROM c ORDER BY id;").code,
        generateLastOfBatch(schema + "WITH c AS (" + both + " UNION ALL " + both + ") SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT x.*, orders.* FROM users AS x JOIN orders ON orders.uid = x.id) "
                            "SELECT * FROM c ORDER BY oid;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT orders.*" + onJoin + ") SELECT * FROM c ORDER BY oid;").code,
    };
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{
                "1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9",
                "1|a|t1|5,2|b|t2|7,1|a|t1|9",
                "10|1|a|t1,11|2|b|t2,12|1|a|t1",
                "1|a|t1|1,2|b|t2|1,3|c|NULL|1",
                "1|a|t1|10|1|a|5,1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9,1|a|t1|12|1|a|9",
                "1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9",
                "10|1|a|5,11|2|b|7,12|1|a|9",
            });
}

// A star over a CTE read under an alias in another CTE, `y.*` of `FROM c AS y`, was
// `asterisk<Y>()`, a struct nothing declares, with no warning (card 645). It stands for the columns
// of the CTE, each read as `y.col` is: `asterisk<cte_0>()` gives the later CTE no column a select can
// name (card 764), beside other columns sqlite_orm counts that star as one, and through the alias a
// CTE read under several names takes it does not compile in a CTE. Unaliased
// `c.*` beside a join, a column list, and the main SELECT reading the star as well. Expected rows
// checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a star over the alias of a CTE in another CTE returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const std::string c = "WITH c AS (SELECT id, name FROM users), ";
    const std::string cList = "WITH c(a, b) AS (SELECT id, name FROM users), ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + c + "d AS (SELECT y.* FROM c AS y) SELECT * FROM d;").code,
        generateLastOfBatch(schema + c + "d AS (SELECT y.* FROM c AS y WHERE y.id > 1) SELECT * FROM d;").code,
        generateLastOfBatch(schema + cList + "d AS (SELECT y.* FROM c AS y) SELECT * FROM d;").code,
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM users), d AS (SELECT y.* FROM c AS y) SELECT * FROM d;")
            .code,
        generateLastOfBatch(schema + c +
                            "d AS (SELECT y.*, o.amount FROM c AS y JOIN orders AS o ON o.uid = y.id) SELECT * FROM d;")
            .code,
        generateLastOfBatch(schema + c +
                            "d AS (SELECT o.oid, y.* FROM orders AS o JOIN c AS y ON y.id = o.uid) SELECT * FROM d;")
            .code,
        generateLastOfBatch(schema + c +
                            "d AS (SELECT c.*, o.amount FROM c JOIN orders AS o ON o.uid = c.id) SELECT * FROM d;")
            .code,
        generateLastOfBatch(schema + cList +
                            "d AS (SELECT y.*, o.amount FROM c AS y JOIN orders AS o ON o.uid = y.a) SELECT * FROM d;")
            .code,
        generateLastOfBatch(
            schema + c + "d AS (SELECT x.*, y.name AS n2 FROM c AS x JOIN c AS y ON y.id = x.id + 1) SELECT * FROM d;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT id, name FROM users) SELECT y.* FROM c AS y;").code,
        generateLastOfBatch(
            schema +
            "WITH c AS (SELECT id, name FROM users) SELECT x.*, y.name FROM c AS x JOIN c AS y ON y.id = x.id + 1;")
            .code,
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string prefix2 = prefix + "using cte_1 = decltype(2_ctealias);\n";
    const std::string listPrefix = prefix2 + "constexpr auto c__a = colalias_a{};\n"
                                             "constexpr auto c__b = colalias_b{};\n";
    const std::string cCte = "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&Users::id, "
                             "&Users::name))), ";
    const std::string cListCte = "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"a\", "
                                 "\"b\").as(select(columns(&Users::id >>= c__a, &Users::name >>= c__b))), ";
    const std::string amountJoin = "alias_column<alias_a<Orders>>(&Orders::amount)), "
                                   "join<alias_a<Orders>>(on(alias_column<alias_a<Orders>>(&Orders::uid) == ";
    const std::string fromD = ", select(asterisk<cte_1>()));";
    const std::string usersColumns = "columns(column<cte_0>(&Users::id), column<cte_0>(&Users::name))";
    REQUIRE(
        statements ==
        std::vector<std::string>{
            prefix2 + cCte + "cte<cte_1>().as(select(" + usersColumns + ")))" + fromD,
            prefix2 + cCte + "cte<cte_1>().as(select(" + usersColumns + ", where(column<cte_0>(&Users::id) > 1))))" +
                fromD,
            listPrefix + cListCte + "cte<cte_1>().as(select(columns(column<cte_0>(c__a), column<cte_0>(c__b)))))" +
                fromD,
            prefix2 +
                "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(asterisk<Users>())), "
                "cte<cte_1>().as(select(columns(column<cte_0>(&Users::id), column<cte_0>(&Users::name), "
                "column<cte_0>(&Users::tag)))))" +
                fromD,
            prefix2 + cCte +
                "cte<cte_1>(std::ignore, std::ignore, &Orders::amount).as(select(columns(column<cte_0>(&Users::id), "
                "column<cte_0>(&Users::name), " +
                amountJoin + "column<cte_0>(&Users::id))))))" + fromD,
            prefix2 + cCte +
                "cte<cte_1>(&Orders::oid, std::ignore, "
                "std::ignore).as(select(columns(alias_column<alias_a<Orders>>(&Orders::oid), "
                "column<cte_0>(&Users::id), column<cte_0>(&Users::name)), join<cte_0>(on(column<cte_0>(&Users::id) "
                "== alias_column<alias_a<Orders>>(&Orders::uid))))))" +
                fromD,
            prefix2 + cCte +
                "cte<cte_1>(std::ignore, std::ignore, &Orders::amount).as(select(columns(column<cte_0>(&Users::id), "
                "column<cte_0>(&Users::name), " +
                amountJoin + "column<cte_0>(&Users::id))))))" + fromD,
            listPrefix + cListCte +
                "cte<cte_1>(std::ignore, std::ignore, &Orders::amount).as(select(columns(column<cte_0>(c__a), "
                "column<cte_0>(c__b), " +
                amountJoin + "column<cte_0>(c__a))))))" + fromD,
            prefix2 +
                "constexpr auto d__id = colalias_a{};\n"
                "constexpr auto d__name = colalias_b{};\n"
                "constexpr auto d__n2 = colalias_c{};\n" +
                cCte +
                "cte<cte_1>(\"id\", \"name\", \"n2\").as(select(columns(alias_column<alias_a<cte_0>>(&Users::id) >>= "
                "d__id, alias_column<alias_a<cte_0>>(&Users::name) >>= d__name, "
                "alias_column<alias_b<cte_0>>(&Users::name) >>= d__n2), from<alias_a<cte_0>>(), "
                "join<alias_b<cte_0>>(on(alias_column<alias_b<cte_0>>(&Users::id) == "
                "alias_column<alias_a<cte_0>>(&Users::id) + 1)))))" +
                fromD,
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
                     "select(asterisk<cte_0>()));",
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
                     "select(columns(asterisk<alias_a<cte_0>>(), alias_column<alias_b<cte_0>>(&Users::name)), "
                     "from<alias_a<cte_0>>(), join<alias_b<cte_0>>(on(alias_column<alias_b<cte_0>>(&Users::id) "
                     "== alias_column<alias_a<cte_0>>(&Users::id) + 1))));",
        });
    REQUIRE(usersOrdersRowValues(statements) == std::vector<std::string>{"1|a,2|b,3|c",
                                                                         "2|b,3|c",
                                                                         "1|a,2|b,3|c",
                                                                         "1|a|t1,2|b|t2,3|c|NULL",
                                                                         "1|a|5,2|b|7,1|a|9",
                                                                         "10|1|a,11|2|b,12|1|a",
                                                                         "1|a|5,2|b|7,1|a|9",
                                                                         "1|a|5,2|b|7,1|a|9",
                                                                         "1|a|b,2|b|c",
                                                                         "1|a,2|b,3|c",
                                                                         "1|a|b,2|b|c"});
}

// `using_()` takes no alias, so its column names the plain table — the joined one's, or for a joined
// CTE that of the source before it — and sqlite_orm collects that into the FROM it infers. A join of
// an aliased table read elsewhere came out as `FROM "1", "orders" "a" JOIN "orders" "a" USING
// ("name")`, `SQL logic error`, and a CTE joined after an aliased table as `FROM "orders", "orders"
// "a" JOIN "1"`, every row twice (card 662). The FROM is written out for both; the last statement
// is the counter-check, an aliased table joined and read by nothing else, left inferred. Expected
// rows checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a USING join of an aliased table or a CTE returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const std::string c = "WITH c AS (SELECT id, name FROM users), ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + c +
                            "d AS (SELECT y.id, y.name, o.amount FROM c AS y JOIN orders AS o USING (name)) SELECT * "
                            "FROM d ORDER BY amount;")
            .code,
        generateLastOfBatch(
            schema + c +
            "d AS (SELECT y.*, o.amount FROM c AS y JOIN orders AS o USING (name)) SELECT * FROM d ORDER BY amount;")
            .code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT id, name FROM users) SELECT c.id, o.amount FROM c JOIN orders AS o "
                            "USING (name) ORDER BY o.amount;")
            .code,
        generateLastOfBatch(schema +
                            "WITH c AS (SELECT name FROM users) SELECT o.amount FROM orders AS o JOIN c USING (name) "
                            "ORDER BY o.amount;")
            .code,
        generateLastOfBatch(schema +
                            "SELECT users.id, o.amount FROM users JOIN orders AS o USING (name) ORDER BY o.amount;")
            .code,
        generateLastOfBatch(schema +
                            "SELECT u.id, o.amount FROM users AS u JOIN orders AS o USING (name) ORDER BY o.amount;")
            .code,
        generateLastOfBatch(schema + "SELECT o.amount FROM orders AS o JOIN users AS u USING (name) ORDER BY o.amount;")
            .code,
    };
    const std::string prefix = "using namespace sqlite_orm::literals;\n"
                               "using cte_0 = decltype(1_ctealias);\n";
    const std::string inCte = prefix +
                              "using cte_1 = decltype(2_ctealias);\n"
                              "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&Users::id, "
                              "&Users::name))), cte<cte_1>(std::ignore, std::ignore, "
                              "&Orders::amount).as(select(columns(column<cte_0>(&Users::id), "
                              "column<cte_0>(&Users::name), alias_column<alias_a<Orders>>(&Orders::amount)), "
                              "from<cte_0>(), join<alias_a<Orders>>(using_(&Orders::name))))), "
                              "select(asterisk<cte_1>(), order_by(column<cte_1>(&Orders::amount))));";
    REQUIRE(
        statements ==
        std::vector<std::string>{
            inCte,
            inCte,
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
                     "select(columns(column<cte_0>(&Users::id), alias_column<alias_a<Orders>>(&Orders::amount)), "
                     "from<cte_0>(), join<alias_a<Orders>>(using_(&Orders::name)), "
                     "order_by(alias_column<alias_a<Orders>>(&Orders::amount))));",
            prefix + "auto rows = storage.with(cte<cte_0>().as(select(&Users::name)), "
                     "select(alias_column<alias_a<Orders>>(&Orders::amount), from<alias_a<Orders>>(), "
                     "join<cte_0>(using_(&Orders::name)), order_by(alias_column<alias_a<Orders>>(&Orders::amount))));",
            "auto rows = storage.select(columns(&Users::id, alias_column<alias_a<Orders>>(&Orders::amount)), "
            "from<Users>(), join<alias_a<Orders>>(using_(&Orders::name)), "
            "order_by(alias_column<alias_a<Orders>>(&Orders::amount)));",
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
            "alias_column<alias_b<Orders>>(&Orders::amount)), from<alias_a<Users>>(), "
            "join<alias_b<Orders>>(using_(&Orders::name)), order_by(alias_column<alias_b<Orders>>(&Orders::amount)));",
            "auto rows = storage.select(alias_column<alias_a<Orders>>(&Orders::amount), "
            "join<alias_b<Users>>(using_(&Users::name)), order_by(alias_column<alias_a<Orders>>(&Orders::amount)));",
        });
    REQUIRE(usersOrdersRowValues(statements) == std::vector<std::string>{"1|a|5,2|b|7,1|a|9",
                                                                         "1|a|5,2|b|7,1|a|9",
                                                                         "1|5,2|7,1|9",
                                                                         "5,7,9",
                                                                         "1|5,2|7,1|9",
                                                                         "1|5,2|7,1|9",
                                                                         "5,7,9"});
}

// `match_t` holds the field it compares, and sqlite_orm walks only the pattern argument of it, so
// a table named inside a MATCH and nowhere else left the select with no FROM to infer: `SELECT 1
// FROM docs WHERE body MATCH 'hello'` went out as `SELECT 1 WHERE ("docs"."body" MATCH 'hello')`
// and threw `SQL logic error` where sqlite3 answers a row (card 1868412795247134567). The second
// statement is the counter-check — the result column names the table where sqlite_orm can see it,
// and that form is left as it was. The third stands for the MATCH against the table name, which
// carried its FROM before this change already: `c<Docs>()->*&fts5::hidden::any` names no recordset
// at all, so the half of the criterion that asks whether anything was named had it covered.
// Expected rows checked against sqlite3 3.51 over `docs(body)` as an FTS5 table holding
// 'hello world' and 'bye'; on master the first of them reads back as `throws`.
TEST_CASE("runtime: a select naming its table inside a MATCH alone returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello';"),
        generate("SELECT body FROM docs WHERE body MATCH 'hello';"),
        generate("SELECT 1 FROM docs WHERE docs MATCH 'hello';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(1, from<Docs>(), where(match(&Docs::body, \"hello\")));",
                              "auto rows = storage.select(&Docs::body, where(match(&Docs::body, \"hello\")));",
                              "auto rows = storage.select(1, from<Docs>(), where(match(c<Docs>()->*&fts5::hidden::any, "
                              "\"hello\")));",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1", "hello world", "1"});
}

// The function spelling of MATCH is generated as the same `match_t`, and its field went past the
// mark the operator spelling puts on it: `SELECT 1 FROM docs WHERE match('hello', body) OR 1` went
// out with no FROM and threw `SQL logic error` where sqlite3 answers both rows (card 488). The
// last statement is the counter-check — the result column names the table where sqlite_orm can
// see it. Expected rows checked against sqlite3 3.51 over `docs(body)` as an FTS5 table holding
// 'hello world' and 'bye'.
TEST_CASE("runtime: a select naming its table inside a function-spelled MATCH alone returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM docs WHERE match('hello', body) OR 1;"),
        generate("SELECT 1 FROM docs WHERE 1 OR match('hello', body);"),
        generate("SELECT body FROM docs WHERE match('hello', body) OR 1;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(match(&Docs::body, \"hello\")), "
                "c(internal::literal_holder<int>{1}))));",
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(internal::literal_holder<int>{1}), "
                "c(match(&Docs::body, \"hello\")))));",
                "auto rows = storage.select(&Docs::body, where(or_(c(match(&Docs::body, \"hello\")), "
                "c(internal::literal_holder<int>{1}))));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1,1", "1,1", "hello world,bye"});
}

// SQLite calls `X MATCH Y` as `match(Y, X)`: the function names the pattern first and the field
// second, so `match('hello', body)` is `body MATCH 'hello'` and FTS5 answers it on its own, while
// sqlite3 refuses `match(body, 'hello')` — `'hello' MATCH body` — with "unable to use function
// MATCH in the requested context" (card 602). The function spelling went out with its arguments in
// the order they were written, so the query sqlite3 runs was generated as the one it refuses.
// Expected rows checked against sqlite3 3.51 over `docs(body)` as an FTS5 table holding
// 'hello world' and 'bye'.
TEST_CASE("runtime: a function-spelled MATCH names its pattern first and returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT body FROM docs WHERE match('hello', body);"),
        generate("SELECT 1 FROM docs WHERE match('bye', body);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(&Docs::body, where(match(&Docs::body, \"hello\")));",
                              "auto rows = storage.select(1, from<Docs>(), where(match(&Docs::body, \"bye\")));",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"hello world", "1"});
}

// The hidden column of an FTS5 table is named after the table, and over an aliased source SQLite
// resolves `docs` to the column of that source: `SELECT 1 FROM docs d WHERE docs MATCH 'hello'`
// answers a row. The column went out as `c<Docs>()->*&fts5::hidden::any`, serialized as
// `"docs"."docs"` beside a FROM naming `"docs" "a"`, and threw `SQL logic error`
// (card 1869569574559549019). Expected rows checked against sqlite3 3.51 over `docs(body)` as an
// FTS5 table holding 'hello world' and 'bye'. The C++20 alias style (`d->*(...)`) is pinned by the
// select tests only: Apple clang lacks `__cpp_consteval`, so sqlite_orm has no C++20 aliases there.
TEST_CASE("runtime: MATCH against the table name of an aliased FTS5 source returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM docs d WHERE docs MATCH 'hello';"),
        generate("SELECT d.body FROM docs AS d WHERE docs MATCH 'hello';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(1, from<alias_a<Docs>>(), "
                              "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));",
                              "auto rows = storage.select(alias_column<alias_a<Docs>>(&Docs::body), "
                              "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1", "hello world"});
}

// A bare `*` over the aliased source reads its row as the plain struct: `get_all<Docs>()` writes
// `FROM "docs"` with no alias, so the hidden column has to name the plain table as well. Naming
// the alias there (`"a"."docs"`) threw `SQL logic error` on prepare. Expected rows checked against
// sqlite3 3.51 over `docs(body)` as an FTS5 table holding 'hello world' and 'bye'.
TEST_CASE("runtime: MATCH against the table name of an aliased FTS5 source under a bare star returns the rows SQLite "
          "returns") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM docs d WHERE docs MATCH 'hello';"),
        generate("SELECT * FROM docs AS d WHERE docs MATCH 'bye';"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.get_all<Docs>(where(match(c<Docs>()->*&fts5::hidden::any, \"hello\")));",
                "auto rows = storage.get_all<Docs>(where(match(c<Docs>()->*&fts5::hidden::any, \"bye\")));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"hello world", "bye"});
}

// A bare `*` writes no alias for its leading source only. A source a constrained join
// brings in is written under its alias by `join<alias_a<Docs>>(on(…))`, so its hidden column names
// the alias too: a `"docs"."docs"` beside `JOIN "docs" "a"` threw `SQL logic error`. A comma source
// reaches sqlite_orm as `join<alias_a<Docs>>(on(true))`, which writes the alias as well. Expected rows checked
// against sqlite3 3.51 with `t` holding (1, 'hello world') and (2, 'bye'): the JOIN answers id 1,
// the comma join and the LEFT JOIN holding the MATCH in its ON answer ids 1 and 2.
TEST_CASE("runtime: MATCH against the table name of a joined aliased FTS5 source under a bare star returns the rows "
          "SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM t JOIN docs d ON t.n = d.body WHERE docs MATCH 'hello';"),
        generate("SELECT * FROM t, docs d WHERE docs MATCH 'bye';"),
        generate("SELECT * FROM t LEFT JOIN docs d ON t.n = d.body AND docs MATCH 'hello';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.get_all<T>(join<alias_a<Docs>>(on(c(&T::n) == "
                              "alias_column<alias_a<Docs>>(&Docs::body))), "
                              "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));",
                              "auto rows = storage.get_all<T>(join<alias_a<Docs>>(on(true)), "
                              "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"bye\")));",
                              "auto rows = storage.get_all<T>(left_join<alias_a<Docs>>(on(c(&T::n) == "
                              "alias_column<alias_a<Docs>>(&Docs::body) and "
                              "match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\"))));",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1", "1,2", "1,2"});
}

// `natural_join<alias_a<Docs>>()` writes a plain `NATURAL JOIN "docs"` wherever it stands in the
// FROM, so the hidden column of such a source names the plain table. A comma after a JOIN is
// written as `join<alias_a<Docs>>(on(true))`, which keeps the alias, and its hidden column names
// the alias with a `*` and without one alike (card 490; before it a plain `CROSS JOIN "docs"`
// stood beside the plain column).
// Expected rows checked against sqlite3 3.51 with `t` and `u` holding 'hello world' and 'bye':
// each statement answers both rows of `t`.
TEST_CASE("runtime: MATCH against the table name of an aliased FTS5 source written without its alias returns the "
          "rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM t JOIN u ON t.n = u.m, docs d WHERE docs MATCH 'hello';"),
        generate("SELECT t.id FROM t JOIN u ON t.n = u.m, docs d WHERE docs MATCH 'hello';"),
        generate("SELECT t.id FROM t JOIN u x ON t.n = x.m, docs d WHERE docs MATCH 'hello';"),
        generate("SELECT t.id FROM t NATURAL JOIN docs d WHERE docs MATCH 'hello';"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.get_all<T>(join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)), "
                "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));",
                "auto rows = storage.select(&T::id, join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)), "
                "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));",
                "auto rows = storage.select(&T::id, join<alias_a<U>>(on(c(&T::n) == "
                "alias_column<alias_a<U>>(&U::m))), join<alias_b<Docs>>(on(true)), "
                "where(match(alias_column<alias_b<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")));",
                "auto rows = storage.select(&T::id, natural_join<alias_a<Docs>>(), "
                "where(match(c<Docs>()->*&fts5::hidden::any, \"hello\")));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1,2", "1,2", "1,2", "1,2"});
}

// A column naming no table is read from the source of the FROM declaring it, the joined one
// included (card 491): before, `m` of `u` came out as `&T::m`, which does not compile. Where the
// code names only the joined table the FROM is spelled out, or the first source is dropped and
// the statement throws `SQL logic error`. Expected rows checked against sqlite3 3.51.0 over the
// fixture.
TEST_CASE("runtime: an unqualified column of a joined table returns the rows SQLite returns") {
    const std::string_view tables = "CREATE TABLE t (id INTEGER PRIMARY KEY, n TEXT);\n"
                                    "CREATE TABLE u (m TEXT);\n";
    const std::vector<std::string> statements{
        generateLastOfBatch(std::string(tables) + "SELECT m FROM t JOIN u ON n = m ORDER BY m;").code,
        generateLastOfBatch(std::string(tables) + "SELECT m FROM t AS a JOIN u ON a.n = m ORDER BY id;").code,
        generateLastOfBatch(std::string(tables) + "SELECT m FROM t JOIN u AS x ON n = m ORDER BY m;").code,
        generateLastOfBatch(std::string(tables) + "SELECT m FROM t, u ORDER BY m;").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(&U::m, join<U>(on(c(&T::n) == &U::m)), order_by(&U::m));",
                "auto rows = storage.select(&U::m, join<U>(on(alias_column<alias_a<T>>(&T::n) == &U::m)), "
                "order_by(alias_column<alias_a<T>>(&T::id)));",
                "auto rows = storage.select(alias_column<alias_a<U>>(&U::m), join<alias_a<U>>(on(c(&T::n) == "
                "alias_column<alias_a<U>>(&U::m))), order_by(alias_column<alias_a<U>>(&U::m)));",
                "auto rows = storage.select(&U::m, from<T>(), cross_join<U>(), order_by(&U::m));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"bye,hello world",
                                                                         "hello world,bye",
                                                                         "bye,hello world",
                                                                         "bye,bye,hello world,hello world"});
}

// The card 490 repro: a comma after a JOIN bringing in an aliased source. It used to come out as
// `cross_join<alias_a<Docs>>()`, which sqlite_orm writes as a plain `CROSS JOIN "docs"`, while the
// column named `"a"."body"` — a source the statement does not have, `SQL logic error`. Written as
// `join<alias_a<Docs>>(on(true))` the alias is there. The same holds for a plain table, under a
// bare `*` (where `cross_join<alias_a<T>>()` beside `get_all<T>()` threw `SQL logic error` too) and in a
// subquery. Expected rows checked against sqlite3 3.51 over the fixture: `t JOIN u` and
// `t JOIN docs` keep two rows each, each paired with both rows of the aliased source.
TEST_CASE("runtime: an aliased source after a comma following a JOIN returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT d.body FROM t JOIN u ON t.n = u.m, docs d ORDER BY d.body;"),
        generate("SELECT x.m FROM t JOIN docs ON t.n = docs.body, u x ORDER BY x.m;"),
        generate("SELECT * FROM t, t x;"),
        generate("SELECT id FROM t WHERE n IN (SELECT x.m FROM t JOIN docs ON t.n = docs.body, u x);"),
        generate("SELECT t.id FROM t JOIN u ON t.n = u.m, docs d WHERE docs MATCH 'hello' ORDER BY t.id;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(alias_column<alias_a<Docs>>(&Docs::body), join<U>(on(c(&T::n) == "
                "&U::m)), join<alias_a<Docs>>(on(true)), order_by(alias_column<alias_a<Docs>>(&Docs::body)));",
                "auto rows = storage.select(alias_column<alias_a<U>>(&U::m), join<Docs>(on(c(&T::n) == "
                "&Docs::body)), join<alias_a<U>>(on(true)), order_by(alias_column<alias_a<U>>(&U::m)));",
                "auto rows = storage.get_all<T>(join<alias_a<T>>(on(true)));",
                "auto rows = storage.select(&T::id, from<T>(), where(in(&T::n, select(alias_column<alias_a<U>>(&U::m), "
                "join<Docs>(on(c(&T::n) == &Docs::body)), join<alias_a<U>>(on(true))))));",
                "auto rows = storage.select(&T::id, join<U>(on(c(&T::n) == &U::m)), join<alias_a<Docs>>(on(true)), "
                "where(match(alias_column<alias_a<Docs>>(c<Docs>()->*&fts5::hidden::any), \"hello\")), "
                "order_by(&T::id));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"bye,bye,hello world,hello world",
                                                                         "bye,bye,hello world,hello world",
                                                                         "1,1,2,2",
                                                                         "1,2",
                                                                         "1,2"});
}

// A bare `*` over an aliased leading source: `get_all<T>()` writes that source as a plain `"t"`, and
// a column qualified with its alias came out as `alias_column<alias_a<T>>`, an `"a"` the statement
// does not have — every one of these threw `SQL logic error` on prepare (card 476). The column is
// the plain table's now; the self-join keeps the alias of its second source, and an alias on the
// second source only was plain already. `natural_join<alias_b<T>>()` writes no alias either, so a
// column qualified with it names the plain table too; on master the last two named an alias the
// statement never writes and threw. Expected rows checked against sqlite3 3.51.0 over the fixture.
TEST_CASE("runtime: a star over an aliased leading source returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM t a JOIN u b ON a.n = b.m ORDER BY a.id;"),
        generate("SELECT * FROM t a LEFT JOIN u b ON a.n = b.m WHERE b.m = 'bye';"),
        generate("SELECT * FROM t x, u y WHERE x.n = y.m AND y.m = 'hello world';"),
        generate("SELECT * FROM t a JOIN t b ON a.id = b.id + 1;"),
        generate("SELECT * FROM t JOIN u b ON t.n = b.m ORDER BY t.id;"),
        generate("SELECT * FROM t NATURAL JOIN u b WHERE b.m = 'bye' ORDER BY t.id;"),
        generate("SELECT * FROM t a NATURAL JOIN u b WHERE b.m = 'bye' ORDER BY a.id;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.get_all<T>(join<alias_b<U>>(on(c(&T::n) == alias_column<alias_b<U>>(&U::m))), "
                "order_by(&T::id));",
                "auto rows = storage.get_all<T>(left_join<alias_b<U>>(on(c(&T::n) == "
                "alias_column<alias_b<U>>(&U::m))), where(alias_column<alias_b<U>>(&U::m) == \"bye\"));",
                "auto rows = storage.get_all<T>(join<alias_b<U>>(on(true)), where(c(&T::n) == "
                "alias_column<alias_b<U>>(&U::m) and alias_column<alias_b<U>>(&U::m) == \"hello world\"));",
                "auto rows = storage.get_all<T>(join<alias_b<T>>(on(c(&T::id) == alias_column<alias_b<T>>(&T::id) + "
                "1)));",
                "auto rows = storage.get_all<T>(join<alias_a<U>>(on(c(&T::n) == alias_column<alias_a<U>>(&U::m))), "
                "order_by(&T::id));",
                "auto rows = storage.get_all<T>(natural_join<alias_a<U>>(), where(c(&U::m) == \"bye\"), "
                "order_by(&T::id));",
                "auto rows = storage.get_all<T>(natural_join<alias_b<U>>(), where(c(&U::m) == \"bye\"), "
                "order_by(&T::id));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1,2", "2", "1", "2", "1,2", "1,2", "1,2"});
}

// A column a subquery qualifies with the alias of an enclosing query's source reads that query's
// row. The code generated before named `&A::n`, a struct nothing declares, and did not compile
// (card 577); a subquery's own alias took `alias_a` again as well, the SQL name of the outer one.
// Expected rows checked against sqlite3 3.51.0 over the fixture.
TEST_CASE("runtime: a subquery reads the row of an enclosing query's alias") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM t a WHERE EXISTS (SELECT 1 FROM u p WHERE p.m = a.n AND p.m = 'bye');"),
        generate("SELECT * FROM t a WHERE a.n IN (SELECT m FROM u WHERE u.m <= a.n AND u.m <> 'bye');"),
        generate("SELECT a.id FROM t a WHERE EXISTS (SELECT 1 FROM u p WHERE p.m = a.n AND a.id > 1);"),
        generate("SELECT a.id FROM t a WHERE EXISTS (SELECT 1 FROM u p WHERE EXISTS (SELECT 1 FROM t b WHERE b.n = "
                 "p.m AND b.id = a.id AND a.id = 1));"),
        generate("SELECT a.id FROM t a WHERE EXISTS (SELECT 1 FROM t WHERE t.id = a.id + 1);"),
        generate("SELECT * FROM t a WHERE EXISTS (SELECT 1 FROM t b WHERE b.id = a.id + 1);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.get_all<T>(where(exists(select(1, from<alias_b<U>>(), "
                "where(alias_column<alias_b<U>>(&U::m) == &T::n and alias_column<alias_b<U>>(&U::m) == \"bye\")))));",
                "auto rows = storage.get_all<T>(where(in(&T::n, select(&U::m, from<U>(), where(c(&U::m) <= &T::n and "
                "c(&U::m) != \"bye\")))));",
                "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), "
                "where(exists(select(1, from<alias_b<U>>(), where(alias_column<alias_b<U>>(&U::m) == "
                "alias_column<alias_a<T>>(&T::n) and alias_column<alias_a<T>>(&T::id) > 1)))));",
                "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), "
                "where(exists(select(1, from<alias_b<U>>(), where(exists(select(1, from<alias_c<T>>(), "
                "where(alias_column<alias_c<T>>(&T::n) == alias_column<alias_b<U>>(&U::m) and "
                "alias_column<alias_c<T>>(&T::id) == alias_column<alias_a<T>>(&T::id) and "
                "alias_column<alias_a<T>>(&T::id) == 1))))))));",
                "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), "
                "where(exists(select(1, from<T>(), where(c(&T::id) == alias_column<alias_a<T>>(&T::id) + 1)))));",
                "auto rows = storage.get_all<T>(where(exists(select(1, from<alias_b<T>>(), "
                "where(alias_column<alias_b<T>>(&T::id) == c(&T::id) + 1)))));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"2", "1", "2", "1", "1", "1"});
}

// A star whose aliased source a subquery reads past a FROM of its own reading the table plain keeps
// the alias. Written as the plain `"t"` the generated `a.id` was the subquery's `id`: `t.id = t.id +
// 1` holds for no row (card 630). Expected rows checked against sqlite3 3.51.0 over the fixture;
// the `asterisk<alias_a<T>>()` row is printed by its id.
TEST_CASE("runtime: a star keeps the alias a subquery reads past the plain table") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM t a WHERE EXISTS (SELECT 1 FROM t WHERE t.id = a.id + 1);"),
        generate("SELECT * FROM t a WHERE EXISTS (SELECT * FROM t b WHERE b.id = a.id + 1);"),
        generate("SELECT * FROM t a WHERE EXISTS (SELECT 1 FROM u WHERE EXISTS (SELECT 1 FROM t WHERE t.n = u.m AND "
                 "t.id = a.id - 1));"),
        generate("SELECT * FROM t a ORDER BY (SELECT count(*) FROM t WHERE t.id > a.id);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(asterisk<alias_a<T>>(), from<alias_a<T>>(), where(exists(select(1, "
                "from<T>(), where(c(&T::id) == alias_column<alias_a<T>>(&T::id) + 1)))));",
                "auto rows = storage.select(asterisk<alias_a<T>>(), from<alias_a<T>>(), "
                "where(exists(select(asterisk<T>(), from<T>(), where(c(&T::id) == alias_column<alias_a<T>>(&T::id) + "
                "1)))));",
                "auto rows = storage.select(asterisk<alias_a<T>>(), from<alias_a<T>>(), where(exists(select(1, "
                "from<U>(), where(exists(select(1, from<T>(), where(c(&T::n) == &U::m and c(&T::id) == "
                "alias_column<alias_a<T>>(&T::id) - 1))))))));",
                "auto rows = storage.select(asterisk<alias_a<T>>(), from<alias_a<T>>(), order_by(select(count<T>(), "
                "from<T>(), where(c(&T::id) > alias_column<alias_a<T>>(&T::id)))));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1", "1", "2", "2,1"});
}

// An aliased source joined with the same table read plainly, and a subquery of its own tables:
// the FROM sqlite_orm infers collected `u` into the outer select, `FROM "u", "t" "a" JOIN "t"`,
// and answered every row twice. Expected rows checked against sqlite3 3.51.0 over the fixture.
TEST_CASE("runtime: an alias joined with its plain table keeps its FROM past a subquery") {
    const std::vector<std::string> statements{
        generate("SELECT * FROM t a JOIN t ON a.id = t.id WHERE EXISTS (SELECT 1 FROM u WHERE u.m = a.n);"),
        generate("SELECT a.id FROM t a JOIN t ON a.id = t.id WHERE EXISTS (SELECT 1 FROM u WHERE u.m = a.n);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(asterisk<alias_a<T>>(), from<alias_a<T>>(), "
                "join<T>(on(alias_column<alias_a<T>>(&T::id) == &T::id)), where(exists(select(1, from<U>(), "
                "where(c(&U::m) == alias_column<alias_a<T>>(&T::n))))));",
                "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), "
                "join<T>(on(alias_column<alias_a<T>>(&T::id) == &T::id)), where(exists(select(1, from<U>(), "
                "where(c(&U::m) == alias_column<alias_a<T>>(&T::n))))));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1,2", "1,2"});
}

// A table a subquery reads under an alias only names the enclosing query's source of that
// table. The code generated before compared the subquery's alias with itself and dropped its
// FROM (card 612). Expected rows checked against sqlite3 3.51.0 over the fixture.
TEST_CASE("runtime: a subquery's aliased table name reads the enclosing query's row") {
    const std::vector<std::string> statements{
        generate("SELECT EXISTS (SELECT id FROM t x WHERE x.id > t.id) FROM t;"),
        generate("SELECT id FROM t WHERE EXISTS (SELECT 1 FROM t x WHERE x.id > t.id);"),
        generate("SELECT (SELECT count(*) FROM t x WHERE x.id >= t.id) FROM t;"),
        generate("SELECT id FROM t WHERE EXISTS (SELECT 1 FROM u WHERE EXISTS (SELECT 1 FROM t x WHERE x.n = u.m "
                 "AND x.id < t.id));"),
        generate("SELECT id FROM t WHERE EXISTS (SELECT 1 FROM t x, t WHERE x.id > t.id);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(cast<bool>(exists(select(alias_column<alias_a<T>>(&T::id), "
                "from<alias_a<T>>(), where(alias_column<alias_a<T>>(&T::id) > &T::id)))), from<T>());",
                "auto rows = storage.select(&T::id, from<T>(), where(exists(select(1, from<alias_a<T>>(), "
                "where(alias_column<alias_a<T>>(&T::id) > &T::id)))));",
                "auto rows = storage.select(select(count<alias_a<T>>(), from<alias_a<T>>(), "
                "where(alias_column<alias_a<T>>(&T::id) >= &T::id)), from<T>());",
                "auto rows = storage.select(&T::id, from<T>(), where(exists(select(1, from<U>(), "
                "where(exists(select(1, from<alias_a<T>>(), where(alias_column<alias_a<T>>(&T::n) == &U::m and "
                "alias_column<alias_a<T>>(&T::id) < &T::id))))))));",
                "auto rows = storage.select(&T::id, from<T>(), where(exists(select(1, from<alias_a<T>, T>(), "
                "where(alias_column<alias_a<T>>(&T::id) > &T::id)))));",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1,0", "1", "2,1", "2", "1,2"});
}

// The row an UPDATE or a DELETE changes, named by its table inside a subquery reading that table
// under an alias only. Run in turn over `t` holding (1, 'hello world') and (2, 'bye'), sqlite3
// 3.51.0 leaves `UPDATE t SET n = 'bye' WHERE EXISTS (SELECT 1 FROM t x WHERE x.id > t.id)` with
// bye,bye and the deduplication `DELETE FROM t WHERE EXISTS (SELECT 1 FROM t x WHERE x.n = t.n
// AND x.id < t.id)` with 1. The code generated before compared the alias with itself, dropped the
// subquery's FROM and left hello world,bye and 1,2 (card 612).
TEST_CASE("runtime: a subquery's aliased table name reads the row an UPDATE or a DELETE changes") {
    const std::vector<std::string> statements{
        generate("UPDATE t SET n = 'bye' WHERE EXISTS (SELECT 1 FROM t x WHERE x.id > t.id);") + " " +
            generate("SELECT n FROM t;"),
        generate("DELETE FROM t WHERE EXISTS (SELECT 1 FROM t x WHERE x.n = t.n AND x.id < t.id);") + " " +
            generate("SELECT id FROM t;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "storage.update_all(set(c(&T::n) = \"bye\"), where(exists(select(1, from<alias_a<T>>(), "
                "where(alias_column<alias_a<T>>(&T::id) > &T::id))))); auto rows = storage.select(&T::n);",
                "storage.remove_all<T>(where(exists(select(1, from<alias_a<T>>(), "
                "where(alias_column<alias_a<T>>(&T::n) == &T::n and alias_column<alias_a<T>>(&T::id) < "
                "&T::id))))); auto rows = storage.select(&T::id);",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"bye,bye", "1"});
}

// A subquery's alias naming the same as the enclosing query's, over a table that has no column of
// the qualified name: SQLite resolves `u.n` and `u.id` under `FROM u AS U` to the enclosing `t AS
// u`, since `u` declares neither. sqlite3 3.51.0 answers 2, 2 and 1,1 over the fixture and leaves
// 1 after the DELETE. The code generated before wrote `&U::n`, a member `U` has not (card 620).
TEST_CASE("runtime: a column a subquery's alias does not declare reads the enclosing alias of that name") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, n TEXT); CREATE TABLE u(m TEXT); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema +
                            "SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM u AS U WHERE U.m = u.n AND u.id > 1);")
            .code,
        generateLastOfBatch(schema +
                            "SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM u AS u WHERE u.m = u.n AND u.id > 1);")
            .code,
        generateLastOfBatch(schema + "SELECT (SELECT count(*) FROM u AS U WHERE U.m <> u.n) FROM t AS u;").code,
        generateLastOfBatch(schema +
                            "DELETE FROM t AS u WHERE EXISTS (SELECT 1 FROM u AS U WHERE U.m = u.n AND u.id > 1);")
                .code +
            " " + generate("SELECT id FROM t;"),
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), "
            "where(exists(select(1, from<alias_b<U>>(), where(alias_column<alias_b<U>>(&U::m) == "
            "alias_column<alias_a<T>>(&T::n) and alias_column<alias_a<T>>(&T::id) > 1)))));",
            "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), "
            "where(exists(select(1, from<alias_b<U>>(), where(alias_column<alias_b<U>>(&U::m) == "
            "alias_column<alias_a<T>>(&T::n) and alias_column<alias_a<T>>(&T::id) > 1)))));",
            "auto rows = storage.select(select(count<alias_b<U>>(), from<alias_b<U>>(), "
            "where(alias_column<alias_b<U>>(&U::m) != alias_column<alias_a<T>>(&T::n))), from<alias_a<T>>());",
            "storage.remove_all<T>(where(exists(select(1, from<alias_a<U>>(), where(alias_column<alias_a<U>>(&U::m) "
            "== &T::n and c(&T::id) > 1))))); auto rows = storage.select(&T::id);",
        });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"2", "2", "1,1", "1"});
}

// A CTE the subquery reads under the name of the enclosing alias, without the qualified column:
// sqlite3 3.51.0 resolves `u.n` to the enclosing `t AS u`, answers 2 for each SELECT over the
// fixture and leaves 1 after the DELETE. The reference came out `column<cte_0>("n")` (card 620).
TEST_CASE("runtime: a column a subquery's CTE does not declare reads the enclosing alias of that name") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, n TEXT); CREATE TABLE u(m TEXT); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c(z) AS (SELECT 'bye') SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM "
                                     "c AS U WHERE U.z = u.n);")
            .code,
        generateLastOfBatch(schema + "WITH c(z) AS (SELECT 'bye') SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM "
                                     "c AS u WHERE u.z = u.n);")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT 'bye' AS z) SELECT id FROM t AS u WHERE EXISTS (SELECT 1 "
                                     "FROM c AS U WHERE U.z = u.n);")
            .code,
        generateLastOfBatch(schema + "WITH u(z) AS (SELECT 'bye') SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM "
                                     "u WHERE u.z = u.n);")
            .code,
        generateLastOfBatch(schema + "WITH c(z) AS (SELECT 'bye') DELETE FROM t AS u WHERE EXISTS (SELECT 1 FROM c "
                                     "AS U WHERE U.z = u.n);")
                .code +
            " " + generate("SELECT id FROM t;"),
    };
    const std::string enclosingN =
        "using namespace sqlite_orm::literals;\n"
        "using cte_0 = decltype(1_ctealias);\n"
        "constexpr auto c__z = colalias_a{};\n"
        "auto rows = storage.with(cte<cte_0>(\"z\").as(select(\"bye\" >>= c__z)), "
        "select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), where(exists(select(1, "
        "from<cte_0>(), where(column<cte_0>(c__z) == alias_column<alias_a<T>>(&T::n)))))));";
    REQUIRE(statements ==
            std::vector<std::string>{
                enclosingN,
                enclosingN,
                enclosingN,
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto u__z = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"z\").as(select(\"bye\" >>= u__z)), "
                "select(alias_column<alias_a<T>>(&T::id), from<alias_a<T>>(), where(exists(select(1, "
                "from<cte_0>(), where(column<cte_0>(u__z) == alias_column<alias_a<T>>(&T::n)))))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__z = colalias_a{};\n"
                "storage.with(cte<cte_0>(\"z\").as(select(\"bye\" >>= c__z)), "
                "remove_all<T>(where(exists(select(1, from<cte_0>(), where(column<cte_0>(c__z) == &T::n)))))); "
                "auto rows = storage.select(&T::id);",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"2", "2", "2", "2", "1"});
}

// A CTE written as `SELECT *` the subquery reads under the name of the enclosing alias: the star
// carries `u`'s one column `m`, so sqlite3 3.51.0 resolves `u.n` and `u.id` to the enclosing `t AS
// u`, answers 2 for each SELECT over the fixture and leaves 1 after the DELETE. The reference came
// out `column<cte_0>(&U::n)`, a member `U` has not (card 632).
TEST_CASE("runtime: a column a subquery's star CTE does not carry reads the enclosing alias of that name") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, n TEXT); CREATE TABLE u(m TEXT); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM u) SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM "
                                     "c AS U WHERE U.m = u.n AND u.id > 1);")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM u) SELECT id FROM t AS u WHERE EXISTS (SELECT 1 FROM "
                                     "c AS u WHERE u.m = u.n AND u.id > 1);")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT u.* FROM u) SELECT id FROM t AS u WHERE EXISTS (SELECT 1 "
                                     "FROM c AS U WHERE U.m = u.n AND u.id > 1);")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT * FROM u) DELETE FROM t AS u WHERE EXISTS (SELECT 1 FROM c "
                                     "AS U WHERE U.m = u.n AND u.id > 1);")
                .code +
            " " + generate("SELECT id FROM t;"),
    };
    const std::string enclosingN =
        "using namespace sqlite_orm::literals;\n"
        "using cte_0 = decltype(1_ctealias);\n"
        "auto rows = storage.with(cte<cte_0>().as(select(asterisk<U>())), select(alias_column<alias_a<T>>(&T::id), "
        "from<alias_a<T>>(), where(exists(select(1, from<cte_0>(), where(column<cte_0>(&U::m) == "
        "alias_column<alias_a<T>>(&T::n) and alias_column<alias_a<T>>(&T::id) > 1))))));";
    REQUIRE(statements ==
            std::vector<std::string>{
                enclosingN,
                enclosingN,
                enclosingN,
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "storage.with(cte<cte_0>().as(select(asterisk<U>())), remove_all<T>(where(exists(select(1, "
                "from<cte_0>(), where(column<cte_0>(&U::m) == &T::n and c(&T::id) > 1)))))); "
                "auto rows = storage.select(&T::id);",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"2", "2", "2", "1"});
}

// A correlated column compared with a constant is wrapped in `c()` as any plain member pointer
// is: the alias a subquery reads the table under used to answer for the qualifier when the code
// decided on the wrap, and `&T::id > 1` compares a member pointer with an int (card 620).
// sqlite3 3.51.0 answers 2 over the fixture, and leaves 1 after the DELETE.
TEST_CASE("runtime: a correlated column of the enclosing table compared with a constant") {
    const std::vector<std::string> statements{
        generate("SELECT id FROM t WHERE EXISTS (SELECT 1 FROM t x WHERE t.id > 1);"),
        generate("DELETE FROM t WHERE EXISTS (SELECT 1 FROM t x WHERE t.id > 1);") + " " +
            generate("SELECT id FROM t;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(&T::id, from<T>(), where(exists(select(1, "
                              "from<alias_a<T>>(), where(c(&T::id) > 1)))));",
                              "storage.remove_all<T>(where(exists(select(1, from<alias_a<T>>(), where(c(&T::id) > "
                              "1))))); auto rows = storage.select(&T::id);",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"2", "1"});
}

// The same table named under the MATCH and by a subquery: the mention under the MATCH is the
// select's own and invisible to sqlite_orm, the one the subquery made is visible and not the
// select's own, so a criterion that weighs one set alone finds a FROM to infer where there is
// none and the table goes out unnamed. sqlite3 3.51 answers a row for each of these over
// `docs(body)` as an FTS5 table holding 'hello world' and 'bye'; without the FROM written out
// both throw `SQL logic error` instead.
TEST_CASE("runtime: a select naming its table under a MATCH and in a subquery returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello' AND EXISTS (SELECT 1 FROM docs);"),
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello' AND (SELECT 1 FROM docs LIMIT 1);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(1, from<Docs>(), where(match(&Docs::body, \"hello\") and "
                              "exists(select(1, from<Docs>()))));",
                              "auto rows = storage.select(1, from<Docs>(), where(c(match(&Docs::body, \"hello\")) and "
                              "select(1, from<Docs>(), limit(1))));",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1", "1"});
}

// sqlite_orm binds every literal, and an OR over a MATCH runs only where SQLite folds the other
// operand away: `body MATCH 'hello' OR 1` answers both rows, while the `body MATCH ? OR ?` it was
// prepared as threw `unable to use function MATCH in the requested context` (card
// 1869456672762627547). The constant is kept in the SQL as a `literal_holder`, on either side and
// under the OR of an AND as well. The fifth statement is the counter-check — an OR of two MATCHes
// has no constant to keep and is left as it was. The last two are constants SQLite does not fold
// even when written into the SQL, so they throw there as well, kept in the SQL or not. Expected
// rows checked against sqlite3 3.45.1 and 3.51 over `docs(body)` as an FTS5 table holding
// 'hello world' and 'bye'; on master the first, third and fourth read back as `throws`, and the
// second only runs because its bound 1 short-circuits the OR before the MATCH is reached.
TEST_CASE("runtime: an OR of a MATCH and a constant returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM docs WHERE (body MATCH 'hello') OR 1;"),
        generate("SELECT 1 FROM docs WHERE 1 OR body MATCH 'hello';"),
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello' OR TRUE;"),
        generate("SELECT 1 FROM docs WHERE (body MATCH 'hello' AND body = 'x') OR 0x1;"),
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello' OR body MATCH 'bye';"),
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello' OR 0;"),
        generate("SELECT 1 FROM docs WHERE body MATCH 'hello' OR 2147483648;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(match(&Docs::body, \"hello\")), "
                "c(internal::literal_holder<int>{1}))));",
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(internal::literal_holder<int>{1}), "
                "c(match(&Docs::body, \"hello\")))));",
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(match(&Docs::body, \"hello\")), "
                "c(internal::literal_holder<bool>{true}))));",
                "auto rows = storage.select(1, where(or_(match(&Docs::body, \"hello\") and c(&Docs::body) == \"x\", "
                "c(internal::literal_holder<int>{0x1}))));",
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(match(&Docs::body, \"hello\")), "
                "c(match(&Docs::body, \"bye\")))));",
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(match(&Docs::body, \"hello\")), "
                "c(internal::literal_holder<int>{0}))));",
                "auto rows = storage.select(1, from<Docs>(), where(or_(c(match(&Docs::body, \"hello\")), "
                "2147483648)));",
            });
    REQUIRE(ftsSelectedRowValues(statements) ==
            std::vector<std::string>{"1,1", "1,1", "1,1", "1,1", "1,1", "throws", "throws"});
}

// `case_<R>` reads every row of the column through the one `R`, while SQLite answers the CASE with
// the value of whichever branch matched. `R` taken from the first branch alone truncated every
// wider branch silently: `CASE WHEN a < 0 THEN 1 ELSE 9223372036854775807 END` came out
// `case_<int>` and read that ELSE back as -1 (card 1866790966522808145). Expected values checked
// against sqlite3 3.51 over `users(a INTEGER)` holding one row with a = 7; on master every line is
// generated `case_<int>` and reads back as -1, -1, 1, 1 and 0.
TEST_CASE("runtime: a CASE reads back the widest branch it can answer with") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN a < 0 THEN 1 ELSE 9223372036854775807 END;"),
        generate("SELECT CASE WHEN a < 0 THEN 1 WHEN a > 0 THEN 9223372036854775807 ELSE 0 END;"),
        generate("SELECT CASE WHEN a < 0 THEN 1 ELSE 1.5 END;"),
        generate("SELECT CASE WHEN a > 0 THEN 1 ELSE 'x' END;"),
        generate("SELECT CASE WHEN a < 0 THEN 1 ELSE 'x' END;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(case_<int64_t>().when(c(&User::a) < 0, "
                "then(1)).else_(9223372036854775807).end());",
                "auto rows = storage.select(case_<int64_t>().when(c(&User::a) < 0, then(1)).when(c(&User::a) > 0, "
                "then(9223372036854775807)).else_(0).end());",
                "auto rows = storage.select(case_<double>().when(c(&User::a) < 0, then(1)).else_(1.5).end());",
                "auto rows = storage.select(case_<std::string>().when(c(&User::a) > 0, then(1)).else_(\"x\").end());",
                "auto rows = storage.select(case_<std::string>().when(c(&User::a) < 0, then(1)).else_(\"x\").end());",
            });
    REQUIRE(selectedValues(statements) ==
            std::vector<std::string>{"9223372036854775807", "9223372036854775807", "1.5", "1", "x"});
}

// A CASE branch naming a column is read through the field of that column: the `case_<R>` over a
// TEXT column used to be `case_<int>`, which compiles and reads every TEXT value back as 0, and
// over an INTEGER one it cut every value past 2^31. Each select is generated over the schema that
// declares `a` and run over a row holding the value the comment names; expected values checked
// against sqlite3 3.51 over `user(a <type>)` holding that one row.
TEST_CASE("runtime: a CASE branch naming a column reads back the column's value") {
    const auto generateOver = [](std::string_view columnType, std::string_view select) {
        return generateLastOfBatch("CREATE TABLE user (a " + std::string(columnType) + ");\n" + std::string(select))
            .code;
    };
    // a = 'text'
    const std::vector<std::string> textStatements{
        generateOver("TEXT NOT NULL", "SELECT CASE WHEN a > '' THEN a ELSE 'x' END FROM user;"),
        generateOver("TEXT NOT NULL", "SELECT CASE WHEN a > '' THEN a ELSE NULL END FROM user;"),
        generateOver("TEXT NOT NULL", "SELECT CASE WHEN a = '' THEN NULL ELSE a END FROM user;"),
    };
    REQUIRE(textStatements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(case_<std::string>().when(c(&User::a) > \"\", "
                "then(&User::a)).else_(\"x\").end()));",
                "auto rows = storage.select(as_optional(case_<std::string>().when(c(&User::a) > \"\", "
                "then(&User::a)).else_(nullptr).end()));",
                "auto rows = storage.select(as_optional(case_<std::string>().when(c(&User::a) == \"\", "
                "then(nullptr)).else_(&User::a).end()));",
            });
    REQUIRE(selectedValues(textStatements, "std::string", "\"text\"") ==
            std::vector<std::string>{"text", "text", "text"});
    // a = 5000000000
    const std::vector<std::string> integerStatements{
        generateOver("INTEGER NOT NULL", "SELECT CASE WHEN a > 0 THEN a ELSE 0 END FROM user;"),
    };
    REQUIRE(integerStatements == std::vector<std::string>{
                                     "auto rows = storage.select(as_optional(case_<int64_t>().when(c(&User::a) > 0, "
                                     "then(&User::a)).else_(0).end()));",
                                 });
    REQUIRE(selectedValues(integerStatements, "int64_t", "5000000000") == std::vector<std::string>{"5000000000"});
    // a = 2.5
    const std::vector<std::string> realStatements{
        generateOver("REAL NOT NULL", "SELECT CASE WHEN a > 0 THEN a ELSE 0 END FROM user;"),
    };
    REQUIRE(realStatements == std::vector<std::string>{
                                  "auto rows = storage.select(as_optional(case_<double>().when(c(&User::a) > 0, "
                                  "then(&User::a)).else_(0).end()));",
                              });
    REQUIRE(selectedValues(realStatements, "double", "2.5") == std::vector<std::string>{"2.5"});
}

// A compound SELECT is read back through `std::common_type` of the types its arms come out as, so
// arms sqlite_orm types `double`, `bool` or `std::string` handed a NULL row back as 0 / false / ""
// on master, exactly as an unwidened plain SELECT did. Widening every arm at once keeps that common
// type defined and carries the NULL. Expected rows checked against sqlite3 3.51 over
// `users(a INTEGER)` holding one row, NULL first and 7 second.
TEST_CASE("runtime: a compound SELECT reads a NULL result column back") {
    const std::vector<std::string> statements{
        generate("SELECT a + 1 UNION SELECT a * 2;"),
        generate("SELECT a + 1 UNION ALL SELECT a * 2;"),
        generate("SELECT a + 1 INTERSECT SELECT a + 1;"),
        generate("SELECT a + 1 EXCEPT SELECT 0 - 1;"),
        generate("SELECT a > 0 UNION SELECT a < 0;"),
        generate("SELECT a || 'x' UNION SELECT a || 'y';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_(select(as_optional(c(&User::a) + 1)), "
                              "select(as_optional(c(&User::a) * 2))));",
                              "auto rows = storage.select(union_all(select(as_optional(c(&User::a) + 1)), "
                              "select(as_optional(c(&User::a) * 2))));",
                              "auto rows = storage.select(intersect(select(as_optional(c(&User::a) + 1)), "
                              "select(as_optional(c(&User::a) + 1))));",
                              "auto rows = storage.select(except(select(as_optional(c(&User::a) + 1)), "
                              "select(as_optional(c(0) - 1))));",
                              "auto rows = storage.select(union_(select(as_optional(c(&User::a) > 0)), "
                              "select(as_optional(c(&User::a) < 0))));",
                              "auto rows = storage.select(union_(select(as_optional(c(&User::a) || \"x\")), "
                              "select(as_optional(c(&User::a) || \"y\"))));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") ==
            std::vector<std::string>{"8", "8", "8", "8", "0", "7x"});
}

// A call is typed by sqlite_orm as the return type its function declares, `int` for `length` and
// `instr`, `std::string` for `upper`, and a compound of calls spelled alike in every arm read a NULL
// row back as 0 / "" on master. Expected rows checked against sqlite3 3.51 over `users(a INTEGER)`
// holding one row, NULL first and 7 second.
TEST_CASE("runtime: a compound SELECT of calls spelled alike reads a NULL result column back") {
    const std::vector<std::string> statements{
        generate("SELECT length(a) UNION SELECT length(a);"),
        generate("SELECT upper(a) UNION ALL SELECT upper(a);"),
        generate("SELECT instr(a, '7') INTERSECT SELECT instr(a, '7');"),
        generate("SELECT length(a) EXCEPT SELECT length(a) WHERE a > 100;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_(select(as_optional(length(&User::a))), "
                              "select(as_optional(length(&User::a)))));",
                              "auto rows = storage.select(union_all(select(as_optional(upper(&User::a))), "
                              "select(as_optional(upper(&User::a)))));",
                              "auto rows = storage.select(intersect(select(as_optional(instr(&User::a, \"7\"))), "
                              "select(as_optional(instr(&User::a, \"7\")))));",
                              "auto rows = storage.select(except(select(as_optional(length(&User::a))), "
                              "select(as_optional(length(&User::a)), where(c(&User::a) > 100))));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"1", "7", "1", "1"});
}

// A call spelled with its result type is typed that type, which holds no NULL, and on master a
// compound of such calls was left without `as_optional`: `nullif(a, 1)` read a NULL row back as ""
// (card 459). Expected first rows checked against sqlite3 3.51 over `user(a TEXT)` holding one
// row, NULL first and 'hi' second.
TEST_CASE("runtime: a compound SELECT of calls spelled with their result type reads a NULL back") {
    const std::vector<std::string> statements{
        generateLastOfBatch("CREATE TABLE user(a TEXT); SELECT nullif(a, 1) FROM user "
                            "UNION ALL SELECT nullif(a, 1) FROM user;")
            .code,
        generateLastOfBatch("CREATE TABLE user(a TEXT); SELECT coalesce(a, 1) FROM user "
                            "UNION ALL SELECT coalesce(a, 1) FROM user;")
            .code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_all(select(as_optional(nullif<std::string>("
                              "&User::a, 1))), select(as_optional(nullif<std::string>(&User::a, 1)))));",
                              "auto rows = storage.select(union_all(select(coalesce<std::string>("
                              "&User::a, 1)), select(coalesce<std::string>(&User::a, 1))));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "1"});
    REQUIRE(selectedValues(statements, "std::optional<std::string>", "\"hi\"") == std::vector<std::string>{"hi", "hi"});
}

// A built-in function is read back as the one type it is declared with, so arms reading different
// columns or tables agree on it, and on master such a compound was left without `as_optional`:
// `upper(b) UNION ALL upper(c)` read the NULL `c` back as "" (card 459). Expected rows checked
// against sqlite3 3.51 over `t(b TEXT, c TEXT)` holding ('x', NULL) and `u(b TEXT)` holding NULL.
TEST_CASE("runtime: a compound SELECT of calls over different columns reads a NULL back") {
    constexpr std::string_view schema = "CREATE TABLE t(b TEXT, c TEXT); CREATE TABLE u(b TEXT); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(std::string(schema) + "SELECT upper(b) FROM t UNION ALL SELECT upper(c) FROM t;").code,
        generateLastOfBatch(std::string(schema) + "SELECT upper(b) FROM t UNION ALL SELECT upper(b) FROM u;").code,
        generateLastOfBatch(std::string(schema) + "SELECT upper(b) FROM t UNION ALL SELECT lower(c) FROM t;").code,
        generateLastOfBatch(std::string(schema) + "SELECT nullif(b, 1) FROM t UNION ALL SELECT nullif(b, 1) FROM u;")
            .code,
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_all(select(as_optional(upper(&T::b))), "
                              "select(as_optional(upper(&T::c)))));",
                              "auto rows = storage.select(union_all(select(as_optional(upper(&T::b))), "
                              "select(as_optional(upper(&U::b)))));",
                              "auto rows = storage.select(union_all(select(as_optional(upper(&T::b))), "
                              "select(as_optional(lower(&T::c)))));",
                              "auto rows = storage.select(union_all(select(as_optional(nullif<std::string>("
                              "&T::b, 1))), select(as_optional(nullif<std::string>(&U::b, 1)))));",
                          });
    REQUIRE(twoTableRowValues(statements) == std::vector<std::string>{"X,NULL", "X,NULL", "X,NULL", "x,NULL"});
}

// sqlite_orm takes every arm of a compound as an argument of the one call and has no nested form:
// `union_(union_(a, b), c)` fails to compile over `highest_level`, a member only `select_t` has.
// Three arms and more of one operator came out nested on master and did not build (card
// 1869498926172735005). Expected first rows checked against sqlite3 3.51 over `users(a INTEGER)`
// holding one row with a = 7: 4 of {4, 8, 14}, 7 of {7, 8, 9}, 8, 7.
TEST_CASE("runtime: a compound of three arms of one operator builds and reads back") {
    const std::vector<std::string> statements{
        generate("SELECT a + 1 UNION SELECT a * 2 UNION SELECT a - 3;"),
        generate("SELECT a UNION ALL SELECT a + 1 UNION ALL SELECT a + 2;"),
        generate("SELECT a + 1 INTERSECT SELECT 8 INTERSECT SELECT a + 1;"),
        generate("SELECT a EXCEPT SELECT a + 1 EXCEPT SELECT a + 2;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_(select(as_optional(c(&User::a) + 1)), "
                              "select(as_optional(c(&User::a) * 2)), select(as_optional(c(&User::a) - 3))));",
                              "auto rows = storage.select(union_all(select(&User::a), select(c(&User::a) + 1), "
                              "select(c(&User::a) + 2)));",
                              "auto rows = storage.select(intersect(select(as_optional(c(&User::a) + 1)), select(8), "
                              "select(as_optional(c(&User::a) + 1))));",
                              "auto rows = storage.select(except(select(&User::a), select(c(&User::a) + 1), "
                              "select(c(&User::a) + 2)));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"4", "7", "8", "7"});
}

// sqlite_orm types the bitwise operators `int`, so a compound of bitwise arms read the int64 SQLite
// computes through a 32-bit truncation: the first statement below over `a = 4294967296` printed 0
// (card 1869499142733039137). Every arm is cast at once, keeping the one common type the row is
// read back through. Expected first rows checked against sqlite3 3.51 over `users(a INTEGER)`
// holding one row: 4294967296, -4294967297, 2147483648 and 4294967296 for a = 4294967296; the same
// with 9223372036854775807, -9223372036854775808 and 4611686018427387903 for a = INT64_MAX; NULL
// throughout for a NULL row.
TEST_CASE("runtime: a compound of bitwise arms reads the whole int64 back") {
    const std::vector<std::string> statements{
        generate("SELECT a | 0 UNION SELECT a & -1;"),
        generate("SELECT ~a UNION ALL SELECT a << 1;"),
        generate("SELECT a >> 1 INTERSECT SELECT a >> 1;"),
        generate("SELECT a | 0 EXCEPT SELECT 0 & 1;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_(select(as_optional(cast<int64_t>(c(&User::a) | 0))), "
                "select(as_optional(cast<int64_t>(c(&User::a) & -1)))));",
                "auto rows = storage.select(union_all(select(as_optional(cast<int64_t>(~c(&User::a)))), "
                "select(as_optional(cast<int64_t>(c(&User::a) << 1)))));",
                "auto rows = storage.select(intersect(select(as_optional(cast<int64_t>(c(&User::a) >> 1))), "
                "select(as_optional(cast<int64_t>(c(&User::a) >> 1)))));",
                "auto rows = storage.select(except(select(as_optional(cast<int64_t>(c(&User::a) | 0))), "
                "select(as_optional(cast<int64_t>(c(0) & 1)))));",
            });
    REQUIRE(selectedValues(statements, "int64_t", "4294967296") ==
            std::vector<std::string>{"4294967296", "-4294967297", "2147483648", "4294967296"});
    REQUIRE(selectedValues(statements, "int64_t", "9223372036854775807") ==
            std::vector<std::string>{"9223372036854775807",
                                     "-9223372036854775808",
                                     "4611686018427387903",
                                     "9223372036854775807"});
    REQUIRE(selectedValues(statements, "std::optional<int64_t>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL", "NULL", "NULL"});
}

// The arms left alone still compile, which is the whole reason they are left alone: an
// `std::optional<double>` beside the `std::optional<int>` a nullable column carries has no common
// type. What the first pair loses by staying as written is nothing — the column's own type carries
// the NULL. The second pair is an `int` beside a `double`, read back as the `double`: on master it
// was left as written and read a NULL row back as 0, and now only the `double` arm is widened, which
// the `int` arm converts to (card 684). Expected rows checked against sqlite3 3.51 over the same
// one-row `users`.
TEST_CASE("runtime: compound arms without one common result type are left compiling as they were") {
    const std::vector<std::string> statements{
        generate("SELECT a + 1 UNION SELECT a;"),
        generate("SELECT a & 1 UNION SELECT a + 1;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(union_(select(c(&User::a) + 1), select(&User::a)));",
                              "auto rows = storage.select(union_(select(c(&User::a) & 1), "
                              "select(as_optional(c(&User::a) + 1))));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"NULL", "NULL"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"7", "1"});
}

// A subquery over the table the outer FROM already names leaves a mention that FROM covers, so the
// outer select looked like it had a FROM to infer while its own code named nothing at all: every
// statement below went out without its table and answered with a single row (card
// 1868936178586092581). Expected rows checked against sqlite3 3.51 over `users(a INTEGER)` holding
// 1, 2 and 3.
TEST_CASE("runtime: a select whose subquery names its own table returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users);"),
        generate("SELECT (SELECT 1 FROM users LIMIT 1) FROM users;"),
        generate("SELECT 1 FROM users WHERE (SELECT 1 FROM users LIMIT 1);"),
        generate("SELECT 1 FROM users ORDER BY (SELECT 1 FROM users LIMIT 1);"),
        generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users) LIMIT 2;"),
        generate("SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM users);"),
        generate("SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users WHERE EXISTS (SELECT 1 FROM users));"),
        generate("SELECT row_number() OVER () FROM users WHERE EXISTS (SELECT 1 FROM users);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Users>()))));",
                "auto rows = storage.select(as_optional(select(1, from<Users>(), limit(1))), from<Users>());",
                "auto rows = storage.select(1, from<Users>(), where(select(1, from<Users>(), limit(1))));",
                "auto rows = storage.select(1, from<Users>(), order_by(select(1, from<Users>(), limit(1))));",
                "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Users>()))), limit(2));",
                "auto rows = storage.select(1, from<alias_a<Users>>(), where(exists(select(1, from<Users>()))));",
                "auto rows = storage.select(1, from<Users>(), where(exists(select(1, from<Users>(), "
                "where(exists(select(1, from<Users>())))))));",
                "auto rows = storage.select(row_number().over(), from<Users>(), "
                "where(exists(select(1, from<Users>()))));",
            });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"1,1,1", "1,1,1", "1,1,1", "1,1,1", "1,1", "1,1,1", "1,1,1", "1,2,3"});
}

// `select(exists(…))` did not compile: sqlite_orm declares no result type for `exists_t` (card
// 482). The `cast<bool>` the column is generated with leaves the value alone. Expected rows checked
// against sqlite3 3.51 over the same three rows: 1,1,1 and 0,0,0 for the plain column, 0,1 for the
// compound and 1 for the IN.
TEST_CASE("runtime: an EXISTS result column reads back the 0 or 1 SQLite answers") {
    const std::vector<std::string> statements{
        generate("SELECT EXISTS (SELECT a FROM users WHERE a > 2) FROM users;"),
        generate("SELECT EXISTS (SELECT a FROM users WHERE a > 3) FROM users;"),
        generate("SELECT EXISTS (SELECT a FROM users WHERE a > 3) FROM users "
                 "UNION SELECT EXISTS (SELECT a FROM users WHERE a > 2) FROM users;"),
        generate("SELECT a FROM users WHERE a IN (SELECT EXISTS (SELECT a FROM users WHERE a > 2) FROM users);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2)))), "
                "from<Users>());",
                "auto rows = storage.select(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 3)))), "
                "from<Users>());",
                "auto rows = storage.select(union_(select(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > "
                "3)))), from<Users>()), select(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2)))), "
                "from<Users>())));",
                "auto rows = storage.select(&Users::a, where(in(&Users::a, select(cast<bool>(exists(select(&Users::a, "
                "where(c(&Users::a) > 2)))), from<Users>()))));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,1,1", "0,0,0", "0,1", "1"});
}

// `exists(…) + 1` did not compile: sqlite_orm declares the arithmetic, ordering and bit operators
// only over an arithmetic operand or an operator argument, and `exists_t` is neither (card 614). The
// `cast<bool>` the operand is generated with leaves the value alone. Expected rows checked against
// sqlite3 3.51 over the same three rows.
TEST_CASE("runtime: an EXISTS under an operator reads back the value SQLite answers") {
    const std::vector<std::string> statements{
        generate("SELECT EXISTS (SELECT a FROM users WHERE a > 2) + 1 FROM users;"),
        generate("SELECT 1 - EXISTS (SELECT a FROM users WHERE a > 3) FROM users;"),
        generate("SELECT a FROM users WHERE EXISTS (SELECT a FROM users WHERE a > 2) < a;"),
        generate("SELECT EXISTS (SELECT a FROM users WHERE a > 2) << 2 FROM users;"),
        generate("SELECT ~EXISTS (SELECT a FROM users WHERE a > 2) FROM users;"),
        generate("SELECT EXISTS (SELECT a FROM users WHERE a > 2) + EXISTS (SELECT a FROM users WHERE a > 3) "
                 "FROM users;"),
        generate("SELECT a FROM users ORDER BY EXISTS (SELECT a FROM users WHERE a > 2) - a;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2)))) + 1, "
                "from<Users>());",
                "auto rows = storage.select(c(1) - cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 3)))), "
                "from<Users>());",
                "auto rows = storage.select(&Users::a, where(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > "
                "2)))) < &Users::a));",
                "auto rows = storage.select(cast<int64_t>(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > "
                "2)))) << 2), from<Users>());",
                "auto rows = storage.select(cast<int64_t>(~cast<bool>(exists(select(&Users::a, where(c(&Users::a) > "
                "2))))), from<Users>());",
                "auto rows = storage.select(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2)))) + "
                "cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 3)))), from<Users>());",
                "auto rows = storage.select(&Users::a, order_by(cast<bool>(exists(select(&Users::a, "
                "where(c(&Users::a) > 2)))) - &Users::a));",
            });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"2,2,2", "1,1,1", "2,3", "4,4,4", "-2,-2,-2", "1,1,1", "3,2,1"});
}

// `coalesce(exists(…), 5)` did not compile: sqlite_orm types COALESCE, IFNULL, NULLIF, IIF, MAX,
// MIN and LIKELY by their arguments, and `exists_t` has no result type (card 623). The `cast<bool>`
// the argument is generated with leaves the value alone, typeof included. Expected rows checked
// against sqlite3 3.45.1 and 3.51.0 over the same three rows.
TEST_CASE("runtime: an EXISTS argument of a function typed by its arguments reads back the value SQLite answers") {
    const std::vector<std::string> statements{
        generate("SELECT coalesce(EXISTS (SELECT a FROM users WHERE a > 2), 5) FROM users;"),
        generate("SELECT ifnull(EXISTS (SELECT a FROM users WHERE a > 3), 5) FROM users;"),
        generate("SELECT nullif(EXISTS (SELECT a FROM users WHERE a > 2), a) FROM users;"),
        generate("SELECT iif(a > 1, EXISTS (SELECT a FROM users WHERE a > 3), a) FROM users;"),
        generate("SELECT max(EXISTS (SELECT a FROM users WHERE a > 2), a) FROM users;"),
        generate("SELECT min(EXISTS (SELECT a FROM users WHERE a > 2)) FROM users;"),
        generate("SELECT likely(EXISTS (SELECT a FROM users WHERE a > 3)) FROM users;"),
        generate("SELECT typeof(coalesce(EXISTS (SELECT a FROM users WHERE a > 2), 5)) FROM users;"),
        generate("SELECT a FROM users WHERE ifnull(EXISTS (SELECT a FROM users WHERE a > 2), 0) = a;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(coalesce(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2)))), "
                "5), from<Users>());",
                "auto rows = storage.select(ifnull(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 3)))), 5), "
                "from<Users>());",
                "auto rows = storage.select(nullif(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2)))), "
                "&Users::a));",
                "auto rows = storage.select(iif(c(&Users::a) > 1, cast<bool>(exists(select(&Users::a, "
                "where(c(&Users::a) > 3)))), &Users::a));",
                "auto rows = storage.select(max(cast<int64_t>(exists(select(&Users::a, where(c(&Users::a) > 2)))), "
                "&Users::a));",
                "auto rows = storage.select(min(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 2))))), "
                "from<Users>());",
                "auto rows = storage.select(likely(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > 3))))), "
                "from<Users>());",
                "auto rows = storage.select(typeof_(coalesce(cast<bool>(exists(select(&Users::a, where(c(&Users::a) > "
                "2)))), 5)), from<Users>());",
                "auto rows = storage.select(&Users::a, where(ifnull(cast<bool>(exists(select(&Users::a, "
                "where(c(&Users::a) > 2)))), 0) == &Users::a));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,1,1",
                                                                      "0,0,0",
                                                                      "NULL,1,1",
                                                                      "1,0,0",
                                                                      "1,2,3",
                                                                      "1",
                                                                      "0,0,0",
                                                                      "integer,integer,integer",
                                                                      "1"});
}

// sqlite_orm types a scalar MAX or MIN by its first argument alone, so `max(c(&Users::a) > 1,
// &Users::a)` read 2 and 3 back as `true` and `max(1, 2.5)` read 2.5 back as 2 (card 625). The first
// argument is cast to the common number of the arguments now. Expected rows checked against sqlite3
// 3.51.0 over the same three rows; `max(3, 2.5)` is the INTEGER 3 there, read back as the `double` 3.
TEST_CASE("runtime: a scalar max or min reads back the value SQLite answers whatever its first argument is typed") {
    const std::vector<std::string> statements{
        generate("SELECT max(a > 1, a) FROM users;"),
        generate("SELECT min(a > 1, 0.5) FROM users;"),
        generate("SELECT min(a > 1, 2) FROM users;"),
        generate("SELECT max(1, 2.5) FROM users;"),
        generate("SELECT max(3, 2.5) FROM users;"),
        generate("SELECT coalesce(max(a > 2, 2.5), 0) FROM users;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(max(cast<int64_t>(c(&Users::a) > 1), &Users::a));",
                              "auto rows = storage.select(min(cast<double>(c(&Users::a) > 1), 0.5));",
                              "auto rows = storage.select(min(cast<int>(c(&Users::a) > 1), 2));",
                              "auto rows = storage.select(max(cast<double>(1), 2.5), from<Users>());",
                              "auto rows = storage.select(max(cast<double>(3), 2.5), from<Users>());",
                              "auto rows = storage.select(coalesce<double>(max(cast<double>(c(&Users::a) > 2), 2.5), "
                              "0));",
                          });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"1,2,3", "0,0.5,0.5", "0,1,1", "2.5,2.5,2.5", "3,3,3", "2.5,2.5,2.5"});
}

// A condition next to a text or a NULL in a COALESCE, IFNULL or NULLIF, and such a call nested in
// another one, did not compile: codegen typed neither, and spelled no result type (card 626). Read
// back through the type now spelled, a condition comes back as SQLite's 0 or 1, as text where a
// text takes part. Expected rows checked against sqlite3 3.37.2 and 3.51.0 over the same rows.
TEST_CASE("runtime: a condition next to a text or a NULL in a call typed by its arguments reads back the value "
          "SQLite answers") {
    const std::vector<std::string> statements{
        generate("SELECT coalesce(a > 1, 'x') FROM users;"),
        generate("SELECT ifnull(a IN (1, 2), 'x') FROM users;"),
        generate("SELECT coalesce(a > 1, NULL) FROM users;"),
        generate("SELECT nullif(a > 1, 'x') FROM users;"),
        generate("SELECT coalesce(nullif(a > 1, 1), 'y') FROM users;"),
        generate("SELECT coalesce(nullif(EXISTS (SELECT a FROM users WHERE a > 5), 1), 'y') FROM users;"),
        generate("SELECT coalesce(EXISTS (SELECT a FROM users WHERE a > 2), 'x') FROM users;"),
        generateLastOfBatch("CREATE TABLE users(a INTEGER); SELECT coalesce(nullif(a, 1), 'y') FROM users;").code,
        generate("SELECT typeof(coalesce(a > 1, 'x')) FROM users;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(coalesce<std::string>(c(&Users::a) > 1, \"x\"));",
                              "auto rows = storage.select(ifnull<std::string>(in(&Users::a, {1, 2}), \"x\"));",
                              "auto rows = storage.select(as_optional(coalesce<bool>(c(&Users::a) > 1, nullptr)));",
                              "auto rows = storage.select(as_optional(nullif<bool>(c(&Users::a) > 1, \"x\")));",
                              "auto rows = storage.select(coalesce<std::string>(nullif(c(&Users::a) > 1, 1), \"y\"));",
                              "auto rows = storage.select(coalesce<std::string>(nullif(cast<bool>(exists(select("
                              "&Users::a, where(c(&Users::a) > 5)))), 1), \"y\"), from<Users>());",
                              "auto rows = storage.select(coalesce<std::string>(cast<bool>(exists(select(&Users::a, "
                              "where(c(&Users::a) > 2)))), \"x\"), from<Users>());",
                              "auto rows = storage.select(coalesce<std::string>(nullif(&Users::a, 1), \"y\"));",
                              "auto rows = storage.select(typeof_(coalesce<std::string>(c(&Users::a) > 1, \"x\")));",
                          });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"0,1,1",
                                                                      "1,1,0",
                                                                      "0,1,1",
                                                                      "0,1,1",
                                                                      "0,y,y",
                                                                      "0,0,0",
                                                                      "1,1,1",
                                                                      "y,2,3",
                                                                      "integer,integer,integer"});

    // A text column beside a condition: `t(b TEXT, c TEXT)` holds ('x', NULL).
    constexpr std::string_view schema = "CREATE TABLE t(b TEXT, c TEXT); CREATE TABLE u(b TEXT); ";
    const std::vector<std::string> textStatements{
        generateLastOfBatch(std::string(schema) + "SELECT coalesce(c, b = 'x') FROM t;").code,
        generateLastOfBatch(std::string(schema) + "SELECT ifnull(c, b > 'y') FROM t;").code,
    };
    REQUIRE(textStatements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(coalesce<std::string>(&T::c, c(&T::b) == \"x\")));",
                "auto rows = storage.select(as_optional(ifnull<std::string>(&T::c, c(&T::b) > \"y\")));",
            });
    REQUIRE(twoTableRowValues(textStatements) == std::vector<std::string>{"1", "0"});
}

// A NULLIF over a condition or a constant is an `std::optional` all the same, so next to a nullable
// column of another type the call around it spells its type (card 626). Expected rows checked
// against sqlite3 3.37.2 and 3.51.0 over the same rows.
TEST_CASE("runtime: a NULLIF over a condition or a constant next to a nullable column reads back the value "
          "SQLite answers") {
    constexpr std::string_view schema = "CREATE TABLE users(a INTEGER); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT coalesce(nullif(a > 1, 1), a) FROM users;"),
        lastOf("SELECT ifnull(nullif(2, 3), a) FROM users;"),
        lastOf("SELECT coalesce(nullif(1, 1), a) FROM users;"),
        lastOf("SELECT coalesce(nullif(a > 1, a > 2), 7) FROM users;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(c(&Users::a) > 1, 1), &Users::a)));",
                "auto rows = storage.select(as_optional(ifnull<int64_t>(nullif(2, 3), &Users::a)));",
                "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(1, 1), &Users::a)));",
                "auto rows = storage.select(coalesce<int>(nullif(c(&Users::a) > 1, c(&Users::a) > 2), "
                "7));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"0,2,3", "2,2,2", "1,2,3", "7,1,7"});
}

// Next to a NOT NULL INTEGER the NULLIF's `std::optional<int>` is the common type sqlite_orm reduces
// the call to, and left unspelled it read 3000000000 back as -1294967296 (card 642), so the call
// spells `int64_t`. Expected values checked against sqlite3 3.51 over a single row holding a = 0, 5
// and 3000000000 in turn.
TEST_CASE("runtime: a NULLIF over a condition or a constant next to a NOT NULL INTEGER keeps the int64") {
    constexpr std::string_view schema = "CREATE TABLE user(a INTEGER NOT NULL); ";
    const auto lastOf = [schema](std::string_view sql) {
        return generateLastOfBatch(std::string(schema) + std::string(sql)).code;
    };
    const std::vector<std::string> statements{
        lastOf("SELECT coalesce(nullif(a > 1, 1), a) FROM user;"),
        lastOf("SELECT coalesce(nullif(1, 1), a) FROM user;"),
        lastOf("SELECT ifnull(nullif(a > 1, 1), a) FROM user;"),
        lastOf("SELECT coalesce(a, nullif(1, 1)) FROM user;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(c(&User::a) > 1, 1), &User::a)));",
                "auto rows = storage.select(as_optional(coalesce<int64_t>(nullif(1, 1), &User::a)));",
                "auto rows = storage.select(as_optional(ifnull<int64_t>(nullif(c(&User::a) > 1, 1), &User::a)));",
                "auto rows = storage.select(as_optional(coalesce<int64_t>(&User::a, nullif(1, 1))));",
            });
    REQUIRE(selectedValues(statements, "int64_t", "0") == std::vector<std::string>{"0", "0", "0", "0"});
    REQUIRE(selectedValues(statements, "int64_t", "5") == std::vector<std::string>{"5", "5", "5", "5"});
    REQUIRE(selectedValues(statements, "int64_t", "3000000000") ==
            std::vector<std::string>{"3000000000", "3000000000", "3000000000", "3000000000"});
}

// The same shape with a column mention inside the subquery: sqlite_orm collected that mention into
// the outer FROM and the rows came out right by accident. Writing the FROM out is what stops the
// outer level from leaning on what a subquery named.
TEST_CASE("runtime: a select leaning on a mention its subquery made returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM users WHERE EXISTS (SELECT a FROM users);"),
        generate("SELECT 1 FROM users ORDER BY (SELECT a FROM users LIMIT 1);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(1, from<Users>(), where(exists(select(&Users::a))));",
                              "auto rows = storage.select(1, from<Users>(), order_by(select(&Users::a, limit(1))));",
                          });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,1,1", "1,1,1"});
}

// The one branch pair with no number over it: an `int64_t` branch beside a REAL one. A `double`
// drops every integer past 2^53 and an `int64_t` the fractional part of a REAL, so a `double` over
// the first statement below — an INTEGER column and an arithmetic branch over it, nothing
// contrived — handed back a value one off the one SQLite answers, silently. `std::string` reads
// both back as SQLite prints them, and it is what the pair widens to (card 1866790966522808145).
// The single row holds a = 9007199254740993, the smallest integer a `double` cannot tell from its
// neighbour; expected values checked against sqlite3 3.51. Through a `case_<double>` the first
// line reads 9007199254740992, and through the `case_<int>` the first branch alone used to name,
// -1.
TEST_CASE("runtime: a CASE over an integer and a REAL branch keeps both values") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN a > 0 THEN a * 1 ELSE 1.5 END;"),
        generate("SELECT CASE WHEN a > 0 THEN 9223372036854775807 ELSE 1.5 END;"),
        generate("SELECT CASE WHEN a < 0 THEN 9223372036854775807 ELSE 1.5 END;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(case_<std::string>().when(c(&User::a) > 0, "
                              "then(c(&User::a) * 1)).else_(1.5).end()));",
                              "auto rows = storage.select(case_<std::string>().when(c(&User::a) > 0, "
                              "then(9223372036854775807)).else_(1.5).end());",
                              "auto rows = storage.select(case_<std::string>().when(c(&User::a) < 0, "
                              "then(9223372036854775807)).else_(1.5).end());",
                          });
    REQUIRE(selectedValues(statements, "int64_t", "9007199254740993") ==
            std::vector<std::string>{"9007199254740993", "9223372036854775807", "1.5"});
}

// A concatenation and a JSON arrow answer with text, so a branch holding one widens the CASE to
// the `std::string` that reads it back: SQLite answers `7x` for the first statement below over
// a = 7 (checked against sqlite3 3.51), and so does the generated select.
TEST_CASE("runtime: a CASE branch holding a concatenation is read through a string") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN a THEN a || 'x' ELSE 1 END;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(case_<std::string>().when(&User::a, "
                              "then(c(&User::a) || \"x\")).else_(1).end()));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"7x"});
}

// What the widening over the branches still cannot reach: `inferTypeFromNode` answers `int` for a
// node whose type the operation knows rather than the literal under it — a CAST, a function call —
// so such a branch widens nothing and the CASE is read through an `int`. SQLite answers `7x` for
// the statement below over a = 7 (checked against sqlite3 3.51) and the generated select answers
// 7. Closing this takes typing an arbitrary SQLite expression, which is its own card; the case pins
// what a user gets until then, and the COVERAGE.md row that says so.
TEST_CASE("runtime: a CASE branch typed by its operation is still read through an int") {
    const std::vector<std::string> statements{
        generate("SELECT CASE WHEN a THEN trim(a || 'x') ELSE 1 END;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(case_<int>().when(&User::a, "
                              "then(trim(c(&User::a) || \"x\"))).else_(1).end()));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"7"});
}

// A scalar subquery as the left operand of an operator used to come out bare — `select(...) > 0` —
// and find no sqlite_orm operator at all (card 1869173227855545793). Quoted with `c()` it compiles
// and serializes the subquery as written. Expected rows checked against sqlite3 3.51 over
// `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: a scalar subquery on the left of an operator returns the rows SQLite returns") {
    const std::vector<std::string> statements{
        generate("SELECT 1 FROM users WHERE (SELECT count(*) FROM users) > 0;"),
        generate("SELECT 1 FROM users WHERE (SELECT count(*) FROM users) = 1;"),
        generate("SELECT 1 FROM users WHERE (SELECT count(*) FROM users) + 1 = 4;"),
        generate("SELECT 1 FROM users WHERE (SELECT count(*) FROM users) * 2 < 7;"),
        generate("SELECT 1 FROM users WHERE (SELECT count(*) FROM users) || 'x' LIKE '3x';"),
        generate("SELECT a FROM users WHERE (SELECT a FROM users ORDER BY a DESC LIMIT 1) > a;"),
    };
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "auto rows = storage.select(1, from<Users>(), where(c(select(count<Users>())) > 0));",
            "auto rows = storage.select(1, from<Users>(), where(c(select(count<Users>())) == 1));",
            "auto rows = storage.select(1, from<Users>(), where(c(select(count<Users>())) + 1 == 4));",
            "auto rows = storage.select(1, from<Users>(), where(c(select(count<Users>())) * 2 < 7));",
            "auto rows = storage.select(1, from<Users>(), where(like(c(select(count<Users>())) || \"x\", \"3x\")));",
            "auto rows = storage.select(&Users::a, where(c(select(&Users::a, order_by(&Users::a).desc(), limit(1))) > "
            "&Users::a));",
        });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,1,1", "", "1,1,1", "1,1,1", "1,1,1", "1,2"});
}

// A CAST to BOOLEAN converts by the NUMERIC affinity BOOLEAN falls through to and never down to 0
// or 1: sqlite3 3.51 answers these over a = 7 with 7, 3 and '7x'. Read through the `cast<bool>` a
// BOOLEAN column's field type used to name, the first came back as 1 (card 1869499233078347299);
// a `cast<double>` would have read it back right but written `CAST(… AS REAL)`, answering 3.5 and
// '7.0x' for the other two. A fractional operand is still truncated: SQLite answers 1.5 over
// a = 1.5, the `CAST(… AS INTEGER)` `cast<int64_t>` writes answers 1, and sqlite_orm has no cast
// that writes NUMERIC.
TEST_CASE("runtime: a CAST to BOOLEAN reads back the number SQLite answers") {
    const std::vector<std::string> statements{
        generate("SELECT CAST(a AS BOOLEAN);"),
        generate("SELECT CAST(a AS BOOLEAN) / 2;"),
        generate("SELECT CAST(a AS BOOLEAN) || 'x';"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(cast<int64_t>(&User::a)));",
                              "auto rows = storage.select(as_optional(cast<int64_t>(&User::a) / 2));",
                              "auto rows = storage.select(as_optional(cast<int64_t>(&User::a) || \"x\"));",
                          });
    REQUIRE(selectedValues(statements) == std::vector<std::string>{"7", "3", "7x"});
    REQUIRE(selectedValues({statements[0]}, "double", "1.5") == std::vector<std::string>{"1"});
}

// A built-in codegen did not know was generated as a `func<Format>()` over a stub whose
// `operator()` answers 0 — code that compiled and ran and printed the wrong value. Generated as
// the built-in sqlite_orm declares, the call answers what SQLite does: sqlite3 3.51 answers these
// with '0!' over a NULL `a`, '7!' over a = 7, and 1577836800 for the epoch. Only names SQLite has
// had since 3.38 are run here, the oldest the platforms this is built on link.
TEST_CASE("runtime: a built-in the validator did not know answers what SQLite does") {
    const std::vector<std::string> statements{
        generate("SELECT format('%d!', a);"),
        generate("SELECT unixepoch('2020-01-01');"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(format(\"%d!\", &User::a)));",
                              "auto rows = storage.select(as_optional(unixepoch(\"2020-01-01\")));",
                          });
    REQUIRE(selectedValues(statements, "std::optional<int>", "std::nullopt") ==
            std::vector<std::string>{"0!", "1577836800"});
    REQUIRE(selectedValues(statements, "std::optional<int>", "7") == std::vector<std::string>{"7!", "1577836800"});
}

// sqlite_orm declares a builtin under some of the names the C library declares a function under —
// `random`, `abs`, `round`, `printf` among them — and the generated code is read under `using
// namespace sqlite_orm;`, so a bare call of one was looked up in both. `random()` did not compile
// at all (`call of overloaded 'random()' is ambiguous`), and the rest compiled into the C
// function: `abs(-5)` was `::abs(int)`, `round(1.5)` became `::round(double)` once <cmath> was in,
// and `printf("hi")` printed `hi` from the program and handed SQLite the count it returned. The
// value can come out the same either way, so what is compared is the SQL that reached SQLite.
TEST_CASE("runtime: a built-in the C library declares too is the call SQLite runs") {
    const std::vector<std::string> statements{
        generate("SELECT typeof(random());"),
        generate("SELECT abs(-5);"),
        generate("SELECT round(1.5);"),
        generate("SELECT printf('hi');"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(typeof_(sqlite_orm::random()));",
                              "auto rows = storage.select(sqlite_orm::abs(-5));",
                              "auto rows = storage.select(sqlite_orm::round(1.5));",
                              "auto rows = storage.select(as_optional(sqlite_orm::printf(\"hi\")));",
                          });
    REQUIRE(executedQueriesAndRows(statements) == std::vector<std::string>{
                                                      "SELECT TYPEOF(RANDOM())",
                                                      "integer",
                                                      "SELECT ABS(?)",
                                                      "5",
                                                      "SELECT ROUND(?)",
                                                      "2",
                                                      "SELECT PRINTF(?)",
                                                      "hi",
                                                  });
}

// With a single argument `printf("")` is an exact match for both the sqlite_orm template and the
// C library's non-template `::printf(const char*, ...)`, and the non-template one won: the program
// printed the format to stdout and handed SQLite the count it returned, so `printf('')`, which
// SQLite answers NULL, came back 0. With a second argument `::printf` needs the ellipsis and the
// template won all along; it is here as the form that never went wrong. The concatenation keeps
// `printf` on its right: a built-in call on the left of `||` with a literal on the right does not
// compile on the headers' legacy branch, which Apple clang takes, whatever the function.
TEST_CASE("runtime: printf with only a format is the SQL printf and answers NULL for an empty one") {
    const std::vector<std::string> statements{
        generate("SELECT printf('');"),
        generate("SELECT 'x' || printf('');"),
        generate("SELECT printf('%d', 1);"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(as_optional(sqlite_orm::printf(\"\")));",
                              "auto rows = storage.select(as_optional(c(\"x\") || sqlite_orm::printf(\"\")));",
                              "auto rows = storage.select(as_optional(sqlite_orm::printf(\"%d\", 1)));",
                          });
    REQUIRE(executedQueriesAndRows(statements) == std::vector<std::string>{
                                                      "SELECT PRINTF(?)",
                                                      "NULL",
                                                      "SELECT ? || PRINTF(?)",
                                                      "NULL",
                                                      "SELECT PRINTF(?, ?)",
                                                      "1",
                                                  });
}

// Over `users` holding 1, 2 and 3 with an index on `a`, sqlite3 3.51.0 answers
// `SELECT a FROM users NOT INDEXED WHERE a > 1` and its INDEXED BY twin with 2,3, leaves
// `UPDATE users INDEXED BY ua SET a = a * 10 WHERE a > 1` with 1,20,30 and then
// `DELETE FROM users NOT INDEXED WHERE a > 1` with 1. The code generated before lost the WHERE
// with the hint and answered 1,2,3; generated without the hint it answers what sqlite3 does.
TEST_CASE("runtime: a statement over a table with an index hint answers the rows SQLite does") {
    const std::vector<std::string> statements{
        generate("SELECT a FROM users NOT INDEXED WHERE a > 1;"),
        generate("SELECT a FROM users INDEXED BY ua WHERE a > 1;"),
        generate("UPDATE users INDEXED BY ua SET a = a * 10 WHERE a > 1;") + " " + generate("SELECT a FROM users;"),
        generate("DELETE FROM users NOT INDEXED WHERE a > 1;") + " " + generate("SELECT a FROM users;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(&Users::a, where(c(&Users::a) > 1));",
                "auto rows = storage.select(&Users::a, where(c(&Users::a) > 1));",
                "storage.update_all(set(c(&Users::a) = c(&Users::a) * 10), where(c(&Users::a) > 1)); auto rows = "
                "storage.select(&Users::a);",
                "storage.remove_all<Users>(where(c(&Users::a) > 1)); auto rows = storage.select(&Users::a);",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"2,3", "2,3", "1,20,30", "1"});
}

// A self-join of an aliased source and a plain one: the bare table name qualifies the plain
// source. It used to reach the alias, so the ON compared the alias with itself — `x.a = x.a + 1`
// held for no row and the selects answered nothing. Expected rows checked against sqlite3 3.51
// over `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: a self-join of an aliased and a plain source returns SQLite's rows") {
    const std::vector<std::string> statements{
        generate("SELECT users.a FROM users AS x JOIN users ON x.a = users.a + 1 ORDER BY users.a;"),
        generate("SELECT x.a FROM users AS x JOIN users ON x.a = users.a + 1 ORDER BY x.a;"),
        generate("SELECT a FROM users WHERE a IN (SELECT users.a FROM users AS x JOIN users ON x.a = users.a + 1);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(&Users::a, join<Users>(on(alias_column<alias_a<Users>>(&Users::a) == "
                "c(&Users::a) + 1)), order_by(&Users::a));",
                "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), "
                "join<Users>(on(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1)), "
                "order_by(alias_column<alias_a<Users>>(&Users::a)));",
                "auto rows = storage.select(&Users::a, from<Users>(), where(in(&Users::a, select(&Users::a, "
                "join<Users>(on(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1))))));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,2", "2,3", "1,2"});
}

// A self-join of a plain source and an aliased one joined to it. The inferred FROM lost the plain
// source to `join<alias_a<Users>>` — sqlite_orm drops the first collected `users` for every join of
// it — and each select threw `SQL logic error` (card 524). Expected rows checked against sqlite3
// 3.51 over `users(a INTEGER)` holding 1, 2 and 3.
TEST_CASE("runtime: a self-join of a plain and an aliased source returns SQLite's rows") {
    const std::vector<std::string> statements{
        generate("SELECT users.a FROM users JOIN users AS x ON x.a = users.a + 1 ORDER BY users.a;"),
        generate("SELECT x.a FROM users JOIN users AS x ON x.a = users.a + 1 ORDER BY x.a;"),
        generate("SELECT users.a FROM users, users x WHERE x.a = users.a + 1 ORDER BY users.a;"),
        generate("SELECT a FROM users WHERE a IN (SELECT users.a FROM users JOIN users AS x ON x.a = users.a + 1);"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(&Users::a, from<Users>(), "
                "join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1)), "
                "order_by(&Users::a));",
                "auto rows = storage.select(alias_column<alias_a<Users>>(&Users::a), from<Users>(), "
                "join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1)), "
                "order_by(alias_column<alias_a<Users>>(&Users::a)));",
                "auto rows = storage.select(&Users::a, from<Users, alias_a<Users>>(), "
                "where(alias_column<alias_a<Users>>(&Users::a) == c(&Users::a) + 1), order_by(&Users::a));",
                "auto rows = storage.select(&Users::a, from<Users>(), where(in(&Users::a, select(&Users::a, "
                "from<Users>(), join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::a) == "
                "c(&Users::a) + 1))))));",
            });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,2", "2,3", "1,2", "1,2"});
}

// Two aliased sources of one table joined to each other, a plain source of it between them or not.
// The inferred FROM lost a source of `t` to `join<alias_b<T>>` — sqlite_orm drops the first
// collected `t` for every join of it — and each select threw `SQL logic error` (card 643). Expected
// rows checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a self-join of two aliased sources returns SQLite's rows") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t AS z USING(Id) WHERE x.Id > 1;").code,
        generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t ON t.Id = x.Id + 1 JOIN t AS z USING(Id);").code,
        generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t ON t.Id = x.Id + 1 JOIN t AS z ON z.Id = x.Id;")
            .code,
        generateLastOfBatch(schema + "SELECT z.Name FROM t AS x LEFT JOIN t AS z ON z.Id = x.Id + 1 ORDER BY x.Id;")
            .code,
        generateLastOfBatch(schema + "SELECT count(*) FROM t AS x JOIN t AS z ON z.Id > x.Id;").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
                "join<alias_b<T>>(using_(&T::Id)), where(alias_column<alias_a<T>>(&T::Id) > 1));",
                "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
                "join<T>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), join<alias_b<T>>(using_(&T::Id)));",
                "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
                "join<T>(on(c(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), "
                "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id))));",
                "auto rows = storage.select(alias_column<alias_b<T>>(&T::Name), from<alias_a<T>>(), "
                "left_join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) == alias_column<alias_a<T>>(&T::Id) + 1)), "
                "order_by(alias_column<alias_a<T>>(&T::Id)));",
                "auto rows = storage.select(count<alias_a<T>>(), from<alias_a<T>>(), "
                "join<alias_b<T>>(on(alias_column<alias_b<T>>(&T::Id) > alias_column<alias_a<T>>(&T::Id))));",
            });
    REQUIRE(correlatedRowValues(statements) ==
            std::vector<std::string>{"orig2,orig3", "orig1,orig2", "orig1,orig2", "orig2,orig3,NULL", "3"});
}

// A bare `*` over a self-join, spelled out by column (card 658): before, `get_all<Users>()` read the
// leading source alone, two of SQLite's columns out of four. Expected rows checked against sqlite3
// 3.51 over the same rows.
TEST_CASE("runtime: a bare star over a self-join returns the columns of every source") {
    const std::string schema(usersOrdersSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT * FROM users x JOIN users z ON z.id = x.id + 1;").code,
        generateLastOfBatch(schema + "SELECT * FROM users x LEFT JOIN users z ON z.id = x.id + 1 WHERE x.id < 3;").code,
        generateLastOfBatch(schema + "SELECT * FROM users x, users z WHERE z.name = x.name;").code,
        generateLastOfBatch(schema + "SELECT * FROM users x JOIN users z USING (id) ORDER BY x.id;").code,
        generateLastOfBatch(schema + "SELECT * FROM users JOIN users z ON z.id = users.id + 1 JOIN orders o ON o.uid = "
                                     "users.id ORDER BY o.oid;")
            .code,
        generateLastOfBatch(schema + "SELECT * FROM users x NATURAL JOIN users z;").code,
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
                "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag), "
                "alias_column<alias_b<Users>>(&Users::id), alias_column<alias_b<Users>>(&Users::name), "
                "alias_column<alias_b<Users>>(&Users::tag)), from<alias_a<Users>>(), "
                "join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) + 1)));",
                "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
                "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag), "
                "alias_column<alias_b<Users>>(&Users::id), alias_column<alias_b<Users>>(&Users::name), "
                "alias_column<alias_b<Users>>(&Users::tag)), from<alias_a<Users>>(), "
                "left_join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) + 1)), where(alias_column<alias_a<Users>>(&Users::id) < 3));",
                "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
                "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag), "
                "alias_column<alias_b<Users>>(&Users::id), alias_column<alias_b<Users>>(&Users::name), "
                "alias_column<alias_b<Users>>(&Users::tag)), from<alias_a<Users>, alias_b<Users>>(), "
                "where(alias_column<alias_b<Users>>(&Users::name) == alias_column<alias_a<Users>>(&Users::name)));",
                "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
                "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), join<alias_b<Users>>(using_(&Users::id)), "
                "order_by(alias_column<alias_a<Users>>(&Users::id)));",
                "auto rows = storage.select(columns(&Users::id, &Users::name, &Users::tag, "
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Orders>>(&Orders::oid), "
                "alias_column<alias_b<Orders>>(&Orders::uid), alias_column<alias_b<Orders>>(&Orders::name), "
                "alias_column<alias_b<Orders>>(&Orders::amount)), from<Users>(), "
                "join<alias_a<Users>>(on(alias_column<alias_a<Users>>(&Users::id) == c(&Users::id) + 1)), "
                "join<alias_b<Orders>>(on(alias_column<alias_b<Orders>>(&Orders::uid) == &Users::id)), "
                "order_by(alias_column<alias_b<Orders>>(&Orders::oid)));",
                "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
                "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), natural_join<alias_b<Users>>());",
            });
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{"1|a|t1|2|b|t2,2|b|t2|3|c|NULL",
                                     "1|a|t1|2|b|t2,2|b|t2|3|c|NULL",
                                     "1|a|t1|1|a|t1,2|b|t2|2|b|t2,3|c|NULL|3|c|NULL",
                                     "1|a|t1|a|t1,2|b|t2|b|t2,3|c|NULL|c|NULL",
                                     "1|a|t1|2|b|t2|10|1|a|5,2|b|t2|3|c|NULL|11|2|b|7,1|a|t1|2|b|t2|12|1|a|9",
                                     "1|a|t1,2|b|t2"});
}

// A bare `*` over a join of different tables, spelled out by column (card 663): before,
// `get_all<Users>(join<Orders>(...))` read the leading table alone, three of SQLite's seven columns.
// USING and NATURAL leave out the column they merge, a LEFT JOIN reads NULL for the row it extends,
// and a compound arm takes the row of seven beside a literal one. Expected rows checked against
// sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a bare star over a join of different tables returns the columns of every source") {
    const std::string schema(usersOrdersSchema);
    const std::vector<CodeGenResult> results{
        generateLastOfBatch(schema + "SELECT * FROM users JOIN orders ON orders.uid = users.id ORDER BY orders.oid;"),
        generateLastOfBatch(schema + "SELECT * FROM users LEFT JOIN orders ON orders.uid = users.id ORDER BY users.id, "
                                     "orders.oid;"),
        generateLastOfBatch(schema + "SELECT * FROM users JOIN orders USING (name) ORDER BY orders.oid;"),
        generateLastOfBatch(schema + "SELECT * FROM users NATURAL JOIN orders ORDER BY oid;"),
        generateLastOfBatch(schema + "SELECT * FROM users u, orders o WHERE o.uid = u.id AND o.amount > 5 ORDER BY "
                                     "o.oid;"),
        generateLastOfBatch(schema + "SELECT * FROM orders CROSS JOIN users WHERE users.id = orders.uid AND users.id = "
                                     "2;"),
        generateLastOfBatch(schema + "SELECT * FROM users JOIN orders ON orders.uid = users.id WHERE orders.oid = 11 "
                                     "UNION ALL SELECT 9, 'z', NULL, 8, 9, 'y', 1;"),
        generateLastOfBatch(schema + "SELECT * FROM users a JOIN orders b ON id = uid ORDER BY oid;"),
    };
    std::vector<std::string> statements;
    for (const CodeGenResult& result: results) {
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
        statements.push_back(result.code);
    }
    REQUIRE(
        statements ==
        std::vector<std::string>{
            "auto rows = storage.select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
            "&Orders::name, &Orders::amount), join<Orders>(on(c(&Orders::uid) == &Users::id)), "
            "order_by(&Orders::oid));",
            "auto rows = storage.select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
            "&Orders::name, &Orders::amount), left_join<Orders>(on(c(&Orders::uid) == &Users::id)), "
            "multi_order_by(order_by(&Users::id), order_by(&Orders::oid)));",
            "auto rows = storage.select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
            "&Orders::amount), join<Orders>(using_(&Orders::name)), order_by(&Orders::oid));",
            "auto rows = storage.select(columns(&Users::id, &Users::name, &Users::tag, &Orders::oid, &Orders::uid, "
            "&Orders::amount), natural_join<Orders>(), order_by(&Orders::oid));",
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
            "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag), "
            "alias_column<alias_b<Orders>>(&Orders::oid), alias_column<alias_b<Orders>>(&Orders::uid), "
            "alias_column<alias_b<Orders>>(&Orders::name), alias_column<alias_b<Orders>>(&Orders::amount)), "
            "from<alias_a<Users>, alias_b<Orders>>(), where(alias_column<alias_b<Orders>>(&Orders::uid) == "
            "alias_column<alias_a<Users>>(&Users::id) and alias_column<alias_b<Orders>>(&Orders::amount) > 5), "
            "order_by(alias_column<alias_b<Orders>>(&Orders::oid)));",
            "auto rows = storage.select(columns(&Orders::oid, &Orders::uid, &Orders::name, &Orders::amount, "
            "&Users::id, &Users::name, &Users::tag), cross_join<Users>(), where(c(&Users::id) == &Orders::uid and "
            "c(&Users::id) == 2));",
            "auto rows = storage.select(union_all(select(columns(&Users::id, &Users::name, &Users::tag, "
            "&Orders::oid, &Orders::uid, &Orders::name, &Orders::amount), join<Orders>(on(c(&Orders::uid) == "
            "&Users::id)), where(c(&Orders::oid) == 11)), select(columns(9, \"z\", nullptr, 8, 9, \"y\", 1))));",
            "auto rows = storage.select(columns(alias_column<alias_a<Users>>(&Users::id), "
            "alias_column<alias_a<Users>>(&Users::name), alias_column<alias_a<Users>>(&Users::tag), "
            "alias_column<alias_b<Orders>>(&Orders::oid), alias_column<alias_b<Orders>>(&Orders::uid), "
            "alias_column<alias_b<Orders>>(&Orders::name), alias_column<alias_b<Orders>>(&Orders::amount)), "
            "join<alias_b<Orders>>(on(c(alias_column<alias_a<Users>>(&Users::id)) == "
            "alias_column<alias_b<Orders>>(&Orders::uid))), order_by(alias_column<alias_b<Orders>>(&Orders::oid)));",
        });
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{"1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9",
                                     "1|a|t1|10|1|a|5,1|a|t1|12|1|a|9,2|b|t2|11|2|b|7,3|c|NULL|NULL|NULL|NULL|NULL",
                                     "1|a|t1|10|1|5,2|b|t2|11|2|7,1|a|t1|12|1|9",
                                     "1|a|t1|10|1|5,2|b|t2|11|2|7,1|a|t1|12|1|9",
                                     "2|b|t2|11|2|b|7,1|a|t1|12|1|a|9",
                                     "11|2|b|7|2|b|t2",
                                     "2|b|t2|11|2|b|7,9|z|NULL|8|9|y|1",
                                     "1|a|t1|10|1|a|5,2|b|t2|11|2|b|7,1|a|t1|12|1|a|9"});
}

// The arms of a compound and a subquery over a self-join, card 658. Expected rows checked against
// sqlite3 3.51 over the same rows; the UNION beside a literal row of six did not compile before.
TEST_CASE("runtime: a bare star over a self-join in a compound arm or a subquery returns the columns of every source") {
    const std::string schema(usersOrdersSchema);
    const std::vector<CodeGenResult> results{
        generateLastOfBatch(schema + "SELECT * FROM users x JOIN users z ON z.id = x.id + 1 UNION ALL SELECT * FROM "
                                     "users a JOIN users b ON b.id = a.id;"),
        generateLastOfBatch(schema + "SELECT * FROM users x JOIN users z ON z.id = x.id + 1 UNION SELECT 9, 'z', NULL, "
                                     "8, 'y', 't';"),
        generateLastOfBatch(schema + "SELECT * FROM users x LEFT JOIN users z ON z.id = x.id + 1 EXCEPT SELECT * FROM "
                                     "users a JOIN users b ON b.id = a.id - 1;"),
        generateLastOfBatch(schema + "SELECT name FROM users WHERE EXISTS (SELECT * FROM users a JOIN users b ON b.id "
                                     "= a.id + 1 WHERE a.id = users.id);"),
    };
    std::vector<std::string> statements;
    for (const CodeGenResult& result: results) {
        REQUIRE(result.warnings == std::vector<CodegenWarning>{});
        statements.push_back(result.code);
    }
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(union_all(select(columns("
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Users>>(&Users::id), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), "
                "join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) + 1))), select(columns("
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Users>>(&Users::id), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), "
                "join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id))))));",
                "auto rows = storage.select(union_(select(columns("
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Users>>(&Users::id), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), "
                "join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) + 1))), select(columns(9, \"z\", nullptr, 8, \"y\", "
                "\"t\"))));",
                "auto rows = storage.select(except(select(columns("
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Users>>(&Users::id), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), "
                "left_join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) + 1))), select(columns("
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Users>>(&Users::id), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), "
                "join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) - 1)))));",
                "auto rows = storage.select(&Users::name, from<Users>(), where(exists(select(columns("
                "alias_column<alias_a<Users>>(&Users::id), alias_column<alias_a<Users>>(&Users::name), "
                "alias_column<alias_a<Users>>(&Users::tag), alias_column<alias_b<Users>>(&Users::id), "
                "alias_column<alias_b<Users>>(&Users::name), alias_column<alias_b<Users>>(&Users::tag)), "
                "from<alias_a<Users>>(), join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == "
                "alias_column<alias_a<Users>>(&Users::id) + 1)), where(alias_column<alias_a<Users>>(&Users::id) == "
                "&Users::id)))));",
            });
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{
                "1|a|t1|2|b|t2,2|b|t2|3|c|NULL,1|a|t1|1|a|t1,2|b|t2|2|b|t2,3|c|NULL|3|c|NULL",
                "1|a|t1|2|b|t2,2|b|t2|3|c|NULL,9|z|NULL|8|y|t",
                "1|a|t1|2|b|t2,2|b|t2|3|c|NULL,3|c|NULL|NULL|NULL|NULL",
                "a,b",
            });
}

// A USING of several columns over a self-join through an alias. Its columns were written as plain
// members of both structs, `on(c(&T::Id) == c(&T::Id) and ...)`, and sqlite_orm answered every pair
// of rows, 9 for 3 — or threw `SQL logic error` between two aliases (card 648). Expected rows
// checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a USING of several columns over a self-join returns SQLite's rows") {
    const std::string schema(correlatedSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT t.Name FROM t AS x JOIN t USING(Id, Name) ORDER BY x.Id;").code,
        generateLastOfBatch(schema + "SELECT z.Name FROM t AS x JOIN t AS z USING(Id, Name) WHERE x.Id > 1;").code,
        generateLastOfBatch(schema + "SELECT z.Name FROM t JOIN t AS z USING(Id, Name);").code,
        generateLastOfBatch(schema +
                            "SELECT z.Name FROM t AS x JOIN t AS y ON y.Id = x.Id + 1 JOIN t AS z USING(Id, Name);")
            .code,
        generateLastOfBatch(schema + "SELECT count(*) FROM t AS x JOIN t USING(Id, Name);").code,
        generateLastOfBatch(schema + "SELECT Name FROM t WHERE Id IN (SELECT z.Id FROM t AS x JOIN t AS z "
                                     "USING(Id, Name) WHERE x.Id <> 2);")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT Id, Name FROM t) SELECT y.Name FROM c AS x JOIN c AS y "
                                     "USING(Id, Name) WHERE x.Id < 3;")
            .code,
    };
    REQUIRE(correlatedRowValues(statements) == std::vector<std::string>{"orig1,orig2,orig3",
                                                                        "orig2,orig3",
                                                                        "orig1,orig2,orig3",
                                                                        "orig1,orig2",
                                                                        "3",
                                                                        "orig1,orig3",
                                                                        "orig1,orig2"});
}

namespace {

    /**
     *  Runs `schemaSql` — the tables, the view `w` and its rows — through the C API into a file
     *  database, then reads the column `k` of every row of `w` back through the generated
     *  `viewStruct` and returns one line per row, `NULL` for an empty `std::optional`. The struct
     *  is mapped with `make_table("w", …)`, which reads a view as it reads a table: the
     *  `make_view` the generated code maps it with is C++26 reflection, which the compiler the
     *  tests run on does not have, so the annotation naming the view is left off the struct
     *  here. What is pinned is the field type — the one the generated code reads the value
     *  SQLite stores into.
     */
    std::vector<std::string> viewFieldValues(std::string_view schemaSql, std::string viewStruct) {
        const TempBuildDir dir;
        const std::filesystem::path databasePath = dir.file("check.sqlite3");

        const std::string annotation = "[[= \"w\"_orm_name]] ";
        const std::size_t annotationAt = viewStruct.find(annotation);
        REQUIRE(annotationAt != std::string::npos);
        viewStruct.erase(annotationAt, annotation.size());

        std::ostringstream program;
        program << "#include <sqlite_orm/sqlite_orm.h>\n"
                   "#include <sqlite3.h>\n"
                   "#include <cstdint>\n"
                   "#include <iostream>\n"
                   "#include <optional>\n"
                   "#include <string>\n"
                   "\n"
                   "template<class V>\n"
                   "void print(const V& value) {\n"
                   "    std::cout << value << '\\n';\n"
                   "}\n"
                   "\n"
                   "template<class V>\n"
                   "void print(const std::optional<V>& value) {\n"
                   "    if(value) {\n"
                   "        print(*value);\n"
                   "    } else {\n"
                   "        std::cout << \"NULL\\n\";\n"
                   "    }\n"
                   "}\n"
                   "\n"
                << viewStruct
                << "\n"
                   "\n"
                   "int main() {\n"
                   "    sqlite3* db = nullptr;\n"
                   "    sqlite3_open(\""
                << databasePath.generic_string()
                << "\", &db);\n"
                   "    sqlite3_exec(db, R\"sql("
                << schemaSql
                << ")sql\", nullptr, nullptr, nullptr);\n"
                   "    sqlite3_close(db);\n"
                   "    using namespace sqlite_orm;\n"
                   "    auto storage = make_storage(\""
                << databasePath.generic_string()
                << "\", make_table(\"w\", make_column(\"k\", &W::k)));\n"
                   "    for(const W& row: storage.get_all<W>()) {\n"
                   "        print(row.k);\n"
                   "    }\n"
                   "    return 0;\n"
                   "}\n";

        const std::filesystem::path cpppath = dir.write("check.cpp", program.str());
        const std::filesystem::path binpath = dir.file("check");
        const std::filesystem::path outpath = dir.file("check.out");

        std::ostringstream cmd;
        cmd << TempBuildDir::compilerCommand();
        cmd << ' ' << cpppath.string();
        cmd << ' ' << TempBuildDir::sqlite3LinkFlags() << " -o " << binpath.string();
        cmd << " && " << binpath.string() << " > " << outpath.string();
        cmd << " 2>&1";

        const int exitCode = TempBuildDir::run(cmd.str());
        std::vector<std::string> lines;
        {
            std::ifstream out(outpath);
            for (std::string line; std::getline(out, line);) {
                lines.push_back(line);
            }
        }
        if (exitCode != 0) {
            WARN("building the generated view struct failed (exit "
                 << exitCode << "); ensure c++, sqlite_orm headers and libsqlite3 are usable");
        }
        REQUIRE(exitCode == 0);
        return lines;
    }

}  // namespace

// A double-quoted name no source declares is the string SQLite reads it as (card 465), and the
// field of a view holding it is a string too: sqlite3 3.51.0 answers `typeof(k)` with 'text' and
// `k` with 'abc' over the view below. The field used to be left to the `int` default and read the
// text back as 0 (card 584).
TEST_CASE("runtime: a view field over a double-quoted string reads the string back") {
    constexpr std::string_view schema = "CREATE TABLE t (v INTEGER); CREATE VIEW w AS SELECT \"abc\" AS k FROM t;";
    const auto result = generateLastOfBatch(schema);
    const std::string viewStruct = "struct [[= \"w\"_orm_name]] W {\n"
                                   "    std::string k;\n"
                                   "};";
    REQUIRE(result.code == viewStruct + "\n"
                                        "\n"
                                        "auto storage = make_storage(\"\",\n"
                                        "    make_view<W>(select(\"abc\", from<T>())));");
    REQUIRE(viewFieldValues(std::string(schema) + " INSERT INTO t VALUES (1);", viewStruct) ==
            std::vector<std::string>{"abc"});
}

// A view field over a COALESCE, an IFNULL or an IIF is the type sqlite_orm reads the call back as,
// the common one of the arguments: over the rows (i, n, r, c) = (NULL, 4, NULL, 0) and
// (3, 4, 1.5, 1) sqlite3 3.51.0 answers 2.5,3 for `coalesce(i, 2.5)`, `ifnull(i, 2.5)`,
// `coalesce(nullif(i, 'x'), 2.5)` and `iif(c, i, 2.5)`, NULL,3 for `coalesce(nullif(i, 'x'), r)`,
// 4,3 for `coalesce(i, n, 2.5)` and 4,4 for `coalesce(n, 2.5)`. The field used to take the type of
// the first argument — an `int64_t` that read the 2.5 back as 2 (card 624). A constant or a NOT NULL
// column among the arguments of a COALESCE or an IFNULL keeps the NULL out, so only the call over
// `nullif(i, 'x')` and `r` holds one (card 675).
TEST_CASE("runtime: a view field over a COALESCE of an integer and a REAL reads the REAL back") {
    constexpr std::string_view table = "CREATE TABLE t(i INTEGER, n INTEGER NOT NULL, r REAL, c INTEGER); ";
    constexpr std::string_view rows = " INSERT INTO t VALUES (NULL, 4, NULL, 0), (3, 4, 1.5, 1);";
    struct Case {
        std::string_view view;
        std::string viewStruct;
        std::string mapping;
        std::vector<std::string> values;
    };
    const std::vector<Case> cases{
        {"CREATE VIEW w AS SELECT coalesce(i, 2.5) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    double k = 0.0;\n"
         "};",
         "make_view<W>(select(coalesce<double>(&T::i, 2.5)))",
         {"2.5", "3"}},
        {"CREATE VIEW w AS SELECT ifnull(i, 2.5) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    double k = 0.0;\n"
         "};",
         "make_view<W>(select(ifnull<double>(&T::i, 2.5)))",
         {"2.5", "3"}},
        {"CREATE VIEW w AS SELECT coalesce(nullif(i, 'x'), 2.5) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    double k = 0.0;\n"
         "};",
         "make_view<W>(select(coalesce(nullif<int64_t>(&T::i, \"x\"), 2.5)))",
         {"2.5", "3"}},
        {"CREATE VIEW w AS SELECT coalesce(nullif(i, 'x'), r) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    std::optional<double> k;\n"
         "};",
         "make_view<W>(select(coalesce(nullif<int64_t>(&T::i, \"x\"), &T::r)))",
         {"NULL", "3"}},
        {"CREATE VIEW w AS SELECT iif(c, i, 2.5) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    std::optional<double> k;\n"
         "};",
         "make_view<W>(select(iif<double>(&T::c, &T::i, 2.5)))",
         {"2.5", "3"}},
        {"CREATE VIEW w AS SELECT coalesce(i, n, 2.5) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    double k = 0.0;\n"
         "};",
         "make_view<W>(select(coalesce<double>(&T::i, &T::n, 2.5)))",
         {"4", "3"}},
        {"CREATE VIEW w AS SELECT coalesce(n, 2.5) AS k FROM t;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    double k = 0.0;\n"
         "};",
         "make_view<W>(select(coalesce(&T::n, 2.5)))",
         {"4", "4"}},
    };
    for (const Case& viewCase: cases) {
        const std::string schema = std::string(table) + std::string(viewCase.view);
        const auto result = generateLastOfBatch(schema);
        REQUIRE(result.code == viewCase.viewStruct +
                                   "\n"
                                   "\n"
                                   "auto storage = make_storage(\"\",\n"
                                   "    " +
                                   viewCase.mapping + ");");
        REQUIRE(viewFieldValues(schema + std::string(rows), viewCase.viewStruct) == viewCase.values);
    }

    // What the field the first argument names reads back: the 2.5 is 2 and nothing says so.
    REQUIRE(viewFieldValues(std::string(table) + "CREATE VIEW w AS SELECT coalesce(i, 2.5) AS k FROM t;" +
                                std::string(rows),
                            "struct [[= \"w\"_orm_name]] W {\n"
                            "    std::optional<int64_t> k;\n"
                            "};") == std::vector<std::string>{"2", "3"});
}

// A view field over a NOT NULL column of the right side of a LEFT JOIN is NULL in a row with no
// match (card 675): `std::string k` read that row back as "" and `int64_t k` as 0. Over t = (1, NULL,
// NULL), (2, 7, 'xyz') and u = (7, 3, 'yy') sqlite3 3.51.0 answers NULL,yy for `u.y` and for `v.y` of
// an alias, and NULL,3 for the unqualified `x`.
TEST_CASE("runtime: a view field over a NOT NULL column of a LEFT JOIN reads the NULL back") {
    constexpr std::string_view tables = "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b TEXT); "
                                        "CREATE TABLE u(id INTEGER PRIMARY KEY, x INTEGER NOT NULL, y TEXT NOT NULL); ";
    constexpr std::string_view rows = " INSERT INTO t VALUES (1, NULL, NULL), (2, 7, 'xyz'); "
                                      "INSERT INTO u VALUES (7, 3, 'yy');";
    struct Case {
        std::string_view view;
        std::string viewStruct;
        std::string mapping;
        std::vector<std::string> values;
    };
    const std::vector<Case> cases{
        {"CREATE VIEW w AS SELECT u.y AS k FROM t LEFT JOIN u ON u.id = t.a;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    std::optional<std::string> k;\n"
         "};",
         "make_view<W>(select(&U::y, left_join<U>(on(c(&U::id) == &T::a))))",
         {"NULL", "yy"}},
        {"CREATE VIEW w AS SELECT x AS k FROM t LEFT JOIN u ON u.id = t.a;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    std::optional<int64_t> k;\n"
         "};",
         "make_view<W>(select(&U::x, left_join<U>(on(c(&U::id) == &T::a))))",
         {"NULL", "3"}},
        {"CREATE VIEW w AS SELECT v.y AS k FROM t LEFT OUTER JOIN u AS v ON v.id = t.a;",
         "struct [[= \"w\"_orm_name]] W {\n"
         "    std::optional<std::string> k;\n"
         "};",
         "make_view<W>(select(alias_column<alias_a<U>>(&U::y), "
         "left_outer_join<alias_a<U>>(on(alias_column<alias_a<U>>(&U::id) == &T::a))))",
         {"NULL", "yy"}},
    };
    for (const Case& viewCase: cases) {
        const std::string schema = std::string(tables) + std::string(viewCase.view);
        const auto result = generateLastOfBatch(schema);
        REQUIRE(result.code == viewCase.viewStruct +
                                   "\n"
                                   "\n"
                                   "auto storage = make_storage(\"\",\n"
                                   "    " +
                                   viewCase.mapping + ");");
        REQUIRE(viewFieldValues(schema + std::string(rows), viewCase.viewStruct) == viewCase.values);
    }

    // A COALESCE with a constant keeps the NULL out, and the field keeps the type the column has.
    const std::string coalesced =
        std::string(tables) + "CREATE VIEW w AS SELECT coalesce(u.y, 'z') AS k FROM t LEFT JOIN u ON u.id = t.a;";
    REQUIRE(generateLastOfBatch(coalesced).code == "struct [[= \"w\"_orm_name]] W {\n"
                                                   "    std::string k;\n"
                                                   "};\n"
                                                   "\n"
                                                   "auto storage = make_storage(\"\",\n"
                                                   "    make_view<W>(select(coalesce(&U::y, \"z\"), "
                                                   "left_join<U>(on(c(&U::id) == &T::a)))));");
    REQUIRE(viewFieldValues(coalesced + std::string(rows),
                            "struct [[= \"w\"_orm_name]] W {\n"
                            "    std::string k;\n"
                            "};") == std::vector<std::string>{"z", "yy"});

    // What the field the schema types reads back: the row with no match is "".
    REQUIRE(viewFieldValues(std::string(tables) + "CREATE VIEW w AS SELECT u.y AS k FROM t LEFT JOIN u ON u.id = t.a;" +
                                std::string(rows),
                            "struct [[= \"w\"_orm_name]] W {\n"
                            "    std::string k;\n"
                            "};") == std::vector<std::string>{"", "yy"});
}

// A double-quoted name no column of a CTE answers is the string SQLite reads it as (card 608):
// over a = 1, 2, 3 sqlite3 3.51.0 answers abc,abc,abc / rowid,rowid,rowid / 1,2,3 / a,a,a below.
// The name used to be written a member `Users` does not declare, and nothing compiled.
TEST_CASE("runtime: a double-quoted name over a CTE reads what sqlite3 reads") {
    const std::vector<std::string> statements{
        generate("WITH c AS (SELECT a FROM users) SELECT \"abc\" FROM c;"),
        generate("WITH c AS (SELECT a FROM users) SELECT \"rowid\" FROM c;"),
        generate("WITH c AS (SELECT a FROM users) SELECT \"a\" FROM c;"),
        generate("WITH c(x) AS (SELECT a FROM users) SELECT \"a\" FROM c;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), select(\"abc\", from<cte_0>()));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), select(\"rowid\", from<cte_0>()));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "auto rows = storage.with(cte<cte_0>().as(select(&Users::a)), select(column<cte_0>(&Users::a)));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__x = colalias_a{};\n"
                "auto rows = storage.with(cte<cte_0>(\"x\").as(select(&Users::a >>= c__x)), select(\"a\", "
                "from<cte_0>()));",
            });
    REQUIRE(selectedRowValues(statements) ==
            std::vector<std::string>{"abc,abc,abc", "rowid,rowid,rowid", "1,2,3", "a,a,a"});
}

// A built-in called by a quoted name is the built-in: over a = 1, 2, 3 sqlite3 3.51.0 answers
// `SELECT "abs"(a - 2)` with 1,0,1, `SELECT "count"(*)` with 3 and `SELECT "iif"(a > 1, a, 0)`
// with 0,2,3. The calls used to be generated as user-defined function stubs registered under the
// quoted spelling, which nothing calls.
TEST_CASE("runtime: a built-in function called by a quoted name reads what sqlite3 reads") {
    const std::vector<std::string> statements{
        generate("SELECT \"abs\"(a - 2) FROM users;"),
        generate("SELECT \"count\"(*) FROM users;"),
        generate("SELECT \"iif\"(a > 1, a, 0) FROM users;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(sqlite_orm::abs(c(&Users::a) - 2));",
                              "auto rows = storage.select(count<Users>());",
                              "auto rows = storage.select(iif(c(&Users::a) > 1, &Users::a, 0));",
                          });
    REQUIRE(selectedRowValues(statements) == std::vector<std::string>{"1,0,1", "3", "0,2,3"});
}

// A row id no column declares, bare and qualified, of a table, of the row an UPDATE or a DELETE
// changes, of an enclosing query and of an alias, and the operand of a predicate and of IS: sqlite3
// 3.51.0 answers the values below over the fixture, the UPDATE and the DELETE running last. The
// references came out `&U::rowid` and `alias_column<alias_a<T>>(&T::rowid)`, members no struct
// declares (card 631). The row id of an alias with no rowid alias is the plain table's, which
// sqlite_orm reads as a source of its own beside the alias, as warned: `count(*)` under `AS v`
// counts 4 rows where sqlite3 counts 2, and `NOT v.rowid` runs, with no row, as in sqlite3.
TEST_CASE("runtime: a row id no column declares") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, n TEXT); CREATE TABLE u(m TEXT); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT rowid FROM u;").code,
        generateLastOfBatch(schema + "SELECT m FROM u WHERE oid > 1 ORDER BY _rowid_ DESC;").code,
        generateLastOfBatch(schema + "SELECT m FROM u WHERE NOT rowid;").code,
        generateLastOfBatch(schema + "SELECT u.rowid FROM t JOIN u ON u.rowid = t.id WHERE t.n = 'bye';").code,
        generateLastOfBatch(schema + "SELECT x.rowid FROM t AS x WHERE x.oid > 1;").code,
        generateLastOfBatch(schema +
                            "SELECT n FROM t WHERE EXISTS (SELECT 1 FROM u WHERE u.rowid = t.id AND u.m = 'bye');")
            .code,
        generateLastOfBatch(schema + "SELECT v.rowid FROM u AS v;").code,
        generateLastOfBatch(schema + "SELECT m FROM u WHERE rowid BETWEEN 2 AND 3 OR m LIKE rowid OR rowid IS NULL;")
            .code,
        generateLastOfBatch(schema + "SELECT m FROM u WHERE rowid IS 2;").code,
        generateLastOfBatch(schema + "SELECT m FROM u WHERE 2 IS NOT oid;").code,
        generateLastOfBatch(schema + "SELECT m FROM u AS v WHERE NOT v.rowid;").code,
        generateLastOfBatch(schema + "SELECT count(*) FROM u AS v WHERE v.rowid > 0;").code,
        generateLastOfBatch(schema + "UPDATE u SET m = 'x' WHERE oid IN (SELECT id FROM t WHERE n = 'bye');").code +
            " " + generate("SELECT m FROM u;"),
        generateLastOfBatch(schema + "DELETE FROM u AS v WHERE v.rowid = 1;").code + " " + generate("SELECT m FROM u;"),
    };
    REQUIRE(statements ==
            std::vector<std::string>{
                "auto rows = storage.select(rowid<U>());",
                "auto rows = storage.select(&U::m, where(c(oid<U>()) > 1), order_by(_rowid_<U>()).desc());",
                "auto rows = storage.select(&U::m, where(not cast<int64_t>(rowid<U>())));",
                "auto rows = storage.select(rowid<U>(), join<U>(on(c(rowid<U>()) == &T::id)), where(c(&T::n) == "
                "\"bye\"));",
                "auto rows = storage.select(alias_column<alias_a<T>>(&T::id), where(alias_column<alias_a<T>>(&T::id) > "
                "1));",
                "auto rows = storage.select(&T::n, from<T>(), where(exists(select(1, from<U>(), where(c(rowid<U>()) == "
                "&T::id and c(&U::m) == \"bye\")))));",
                "auto rows = storage.select(rowid<U>());",
                "auto rows = storage.select(&U::m, where(between(cast<int64_t>(rowid<U>()), 2, 3) or like(&U::m, "
                "rowid<U>()) or is_null(cast<int64_t>(rowid<U>()))));",
                "auto rows = storage.select(&U::m, where(is(cast<int64_t>(rowid<U>()), 2)));",
                "auto rows = storage.select(&U::m, where(is_not(2, cast<int64_t>(oid<U>()))));",
                "auto rows = storage.select(alias_column<alias_a<U>>(&U::m), where(not cast<int64_t>(rowid<U>())));",
                "auto rows = storage.select(count<alias_a<U>>(), from<alias_a<U>, U>(), where(c(rowid<U>()) > 0));",
                "storage.update_all(set(c(&U::m) = \"x\"), where(in(cast<int64_t>(oid<U>()), select(&T::id, "
                "where(c(&T::n) == "
                "\"bye\"))))); auto rows = storage.select(&U::m);",
                "storage.remove_all<U>(where(c(rowid<U>()) == 1)); auto rows = storage.select(&U::m);",
            });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"1,2",
                                                                         "bye",
                                                                         "",
                                                                         "2",
                                                                         "2",
                                                                         "bye",
                                                                         "1,2",
                                                                         "bye",
                                                                         "bye",
                                                                         "hello world",
                                                                         "",
                                                                         "4",
                                                                         "hello world,x",
                                                                         "x"});
}

// The row id of an alias with no rowid alias is the plain table's, and SQLite reads that one from the
// nearest query whose FROM reads the plain table, as warned. A subquery reading the table itself is
// such a query, and so is one sqlite_orm gives the table for the row id of an alias of its own: both
// compare a row id of the subquery's row with itself. sqlite3 3.51.0 answers `bye` for the SELECT
// and leaves `hello world` after the DELETE; the generated code selects no row and removes none.
TEST_CASE("runtime: a row id of an alias a subquery's FROM reads in its place") {
    const std::string schema = "CREATE TABLE t(id INTEGER PRIMARY KEY, n TEXT); CREATE TABLE u(m TEXT); ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + "SELECT m FROM u AS v WHERE EXISTS (SELECT 1 FROM u WHERE u.rowid < v.rowid);")
            .code,
        generateLastOfBatch(schema + "DELETE FROM u WHERE EXISTS (SELECT 1 FROM u x WHERE x.rowid < u.rowid);").code +
            " " + generate("SELECT m FROM u;"),
    };
    REQUIRE(statements == std::vector<std::string>{
                              "auto rows = storage.select(alias_column<alias_a<U>>(&U::m), from<alias_a<U>>(), "
                              "where(exists(select(1, from<U>(), where(c(rowid<U>()) < rowid<U>())))));",
                              "storage.remove_all<U>(where(exists(select(1, where(c(rowid<U>()) < rowid<U>()))))); "
                              "auto rows = storage.select(&U::m);",
                          });
    REQUIRE(ftsSelectedRowValues(statements) == std::vector<std::string>{"", "hello world,bye"});
}

// A CTE reading another CTE with no column list names its column by the member the other CTE reads
// it through, `column<cte_0>(&Users::name)`, so it is read back as `column<cte_1>(&Users::name)`:
// `column<cte_1>("name")` found no column and did not compile (card 655). Expected rows checked
// against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: a column of a CTE over another CTE returns SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const std::vector<std::string> statements{
        generateLastOfBatch(schema +
                            "WITH d AS (SELECT name FROM users), c AS (SELECT name FROM d) SELECT name FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH d AS (SELECT id, name FROM users), c AS (SELECT id, name FROM d) "
                                     "SELECT name, id FROM c WHERE id > 1 ORDER BY id;")
            .code,
        generateLastOfBatch(schema + "WITH d AS (SELECT name FROM users), c AS (SELECT name FROM d), "
                                     "e AS (SELECT name FROM c) SELECT name FROM e;")
            .code,
        generateLastOfBatch(schema + "WITH d(n) AS (SELECT name FROM users), c AS (SELECT n FROM d) SELECT n FROM c;")
            .code,
        generateLastOfBatch(schema +
                            "WITH d AS (SELECT name FROM users), c AS (SELECT name AS m FROM d) SELECT m FROM c;")
            .code,
        generateLastOfBatch(schema +
                            "WITH d AS (SELECT tag FROM users), c AS (SELECT y.tag FROM d AS y) SELECT c.tag FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH d AS (SELECT name FROM users), c AS (SELECT name FROM d) SELECT c.name, "
                                     "orders.amount FROM c JOIN orders ON orders.name = c.name ORDER BY orders.oid;")
            .code,
    };
    const std::string prefix2 = "using namespace sqlite_orm::literals;\n"
                                "using cte_0 = decltype(1_ctealias);\n"
                                "using cte_1 = decltype(2_ctealias);\n";
    const std::string nameCtes = "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(&Users::name)), "
                                 "cte<cte_1>().as(select(column<cte_0>(&Users::name)))), ";
    REQUIRE(statements ==
            std::vector<std::string>{
                prefix2 + nameCtes + "select(column<cte_1>(&Users::name)));",
                prefix2 + "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&Users::id, "
                          "&Users::name))), cte<cte_1>().as(select(columns(column<cte_0>(&Users::id), "
                          "column<cte_0>(&Users::name))))), select(columns(column<cte_1>(&Users::name), "
                          "column<cte_1>(&Users::id)), where(column<cte_1>(&Users::id) > 1), "
                          "order_by(column<cte_1>(&Users::id))));",
                prefix2 + "using cte_2 = decltype(3_ctealias);\n"
                          "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(&Users::name)), "
                          "cte<cte_1>().as(select(column<cte_0>(&Users::name))), "
                          "cte<cte_2>().as(select(column<cte_1>(&Users::name)))), "
                          "select(column<cte_2>(&Users::name)));",
                prefix2 + "constexpr auto d__n = colalias_a{};\n"
                          "auto rows = storage.with(std::make_tuple(cte<cte_0>(\"n\").as(select(&Users::name >>= "
                          "d__n)), cte<cte_1>().as(select(column<cte_0>(d__n)))), select(column<cte_1>(d__n)));",
                prefix2 + nameCtes + "select(column<cte_1>(&Users::name)));",
                prefix2 + "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(&Users::tag)), "
                          "cte<cte_1>().as(select(column<cte_0>(&Users::tag)))), select(column<cte_1>(&Users::tag)));",
                prefix2 + nameCtes +
                    "select(columns(column<cte_1>(&Users::name), &Orders::amount), "
                    "join<Orders>(on(c(&Orders::name) == column<cte_1>(&Users::name))), order_by(&Orders::oid)));",
            });
    REQUIRE(usersOrdersRowValues(statements) ==
            std::vector<std::string>{"a,b,c", "b|2,c|3", "a,b,c", "a,b,c", "a,b,c", "t1,t2,NULL", "a|5,b|7,a|9"});
}

// Two columns of a CTE with no column list read through one member — both sides of a self-join of
// another CTE or of a table, a CTE beside the table it reads — have no member apart: sqlite_orm reads
// `column<cte_1>(&Users::name)` off the first of them, and the second was read as the first. Such a
// CTE is generated with the names of its columns as its column list (cards 655, 673). Expected rows
// checked against sqlite3 3.51 over the same rows.
TEST_CASE("runtime: two columns of a CTE read through one member return SQLite's rows") {
    const std::string schema(usersOrdersSchema);
    const std::string selfJoin = "WITH d AS (SELECT id, name FROM users), c AS (SELECT y.name AS a, z.name AS b FROM d "
                                 "y JOIN d z ON z.id = y.id + 1) ";
    const std::vector<std::string> statements{
        generateLastOfBatch(schema + selfJoin + "SELECT a, b FROM c;").code,
        generateLastOfBatch(schema + selfJoin + "SELECT b FROM c;").code,
        generateLastOfBatch(schema + "WITH d AS (SELECT id, name FROM users), c AS (SELECT d.name AS a, users.name "
                                     "AS b FROM d JOIN users ON users.id = d.id + 1) SELECT b, a FROM c;")
            .code,
        generateLastOfBatch(schema + "WITH c AS (SELECT y.name AS a, z.name AS b FROM users y JOIN users z ON z.id = "
                                     "y.id + 1) SELECT b FROM c;")
            .code,
    };
    const std::string listPrefix = "using namespace sqlite_orm::literals;\n"
                                   "using cte_0 = decltype(1_ctealias);\n"
                                   "using cte_1 = decltype(2_ctealias);\n"
                                   "constexpr auto c__a = colalias_a{};\n"
                                   "constexpr auto c__b = colalias_b{};\n";
    const std::string selfJoinCtes =
        "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&Users::id, &Users::name))), "
        "cte<cte_1>(\"a\", \"b\").as(select(columns(alias_column<alias_a<cte_0>>(&Users::name) >>= c__a, "
        "alias_column<alias_b<cte_0>>(&Users::name) >>= c__b), from<alias_a<cte_0>>(), "
        "join<alias_b<cte_0>>(on(alias_column<alias_b<cte_0>>(&Users::id) == alias_column<alias_a<cte_0>>(&Users::id) "
        "+ 1))))), ";
    REQUIRE(statements ==
            std::vector<std::string>{
                listPrefix + selfJoinCtes + "select(columns(column<cte_1>(c__a), column<cte_1>(c__b))));",
                listPrefix + selfJoinCtes + "select(column<cte_1>(c__b)));",
                listPrefix +
                    "auto rows = storage.with(std::make_tuple(cte<cte_0>().as(select(columns(&Users::id, "
                    "&Users::name))), cte<cte_1>(\"a\", \"b\").as(select(columns(column<cte_0>(&Users::name) >>= "
                    "c__a, &Users::name >>= c__b), join<Users>(on(c(&Users::id) == column<cte_0>(&Users::id) + 1))))), "
                    "select(columns(column<cte_1>(c__b), column<cte_1>(c__a))));",
                "using namespace sqlite_orm::literals;\n"
                "using cte_0 = decltype(1_ctealias);\n"
                "constexpr auto c__a = colalias_a{};\n"
                "constexpr auto c__b = colalias_b{};\n"
                "auto rows = storage.with(cte<cte_0>(\"a\", \"b\").as(select(columns(alias_column<alias_a<Users>>("
                "&Users::name) >>= c__a, alias_column<alias_b<Users>>(&Users::name) >>= c__b), from<alias_a<Users>>(), "
                "join<alias_b<Users>>(on(alias_column<alias_b<Users>>(&Users::id) == alias_column<alias_a<Users>>("
                "&Users::id) + 1)))), select(column<cte_0>(c__b)));",
            });
    REQUIRE(usersOrdersRowValues(statements) == std::vector<std::string>{"a|b,b|c", "b,c", "b|a,c|b", "b,c"});
}
