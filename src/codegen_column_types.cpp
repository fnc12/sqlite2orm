#include "codegen_utils.h"
#include "select_scope_columns.h"

#include <sqlite2orm/utils.h>

#include <utility>

namespace sqlite2orm {

    namespace {

        /** Whether `column` is one of the columns the PRIMARY KEY of `createTable` is over. */
        bool columnIsInPrimaryKey(const CreateTableNode& createTable, const ColumnDef& column) {
            if (column.primaryKey) {
                return true;
            }
            const std::string columnName = normalizeSqlName(column.name);
            for (const TablePrimaryKey& primaryKey: createTable.primaryKeys) {
                for (const KeyColumn& keyColumn: primaryKey.columns) {
                    if (normalizeSqlName(keyColumn.name) == columnName) {
                        return true;
                    }
                }
            }
            return false;
        }

        /**
         *  How many terms of the PRIMARY KEY of `createTable` name `column`. A rowid table keeps
         *  every term, so `PRIMARY KEY(a, a)` is a key of two columns there, while a WITHOUT ROWID
         *  table drops the repeats and keys on `a` alone (checked against sqlite3 3.51.0 through a
         *  foreign key naming no column of such a parent).
         */
        int primaryKeyTermsOfColumn(const CreateTableNode& createTable, const ColumnDef& column) {
            if (column.primaryKey) {
                return 1;
            }
            const std::string columnName = normalizeSqlName(column.name);
            int terms = 0;
            for (const TablePrimaryKey& primaryKey: createTable.primaryKeys) {
                for (const KeyColumn& keyColumn: primaryKey.columns) {
                    if (normalizeSqlName(keyColumn.name) == columnName) {
                        ++terms;
                    }
                }
            }
            if (createTable.withoutRowid && terms > 1) {
                return 1;
            }
            return terms;
        }

        /**
         *  Whether `column` is the rowid alias of `createTable` — the column SQLite stores the
         *  rowid itself in rather than beside. Everything about it is spelling: the declared type
         *  has to be INTEGER and nothing else (an `INT PRIMARY KEY` is an ordinary column with a
         *  rowid of its own behind it), the key has to be over this column alone, and a DESC
         *  spelled on the column takes the alias away while an ASC, or a DESC spelled in the
         *  table-level `PRIMARY KEY(x DESC)` form, leaves it. A WITHOUT ROWID table has no rowid
         *  to alias at all. Checked against sqlite3 3.51.0 through `PRAGMA table_info`.
         *
         *  The table-level half of the rule is `columnAloneInTableKeyIsRowidAlias`, which codegen
         *  asks about a key it is about to write with one column rather than about the written
         *  one; here it is asked about the key the table really spells, so a key of two terms —
         *  `PRIMARY KEY(a, a)` included — is no alias.
         */
        bool columnIsRowidAlias(const CreateTableNode& createTable, const ColumnDef& column) {
            if (column.primaryKey) {
                if (createTable.withoutRowid || normalizeSqlName(column.typeName) != "integer") {
                    return false;
                }
                size_t columnKeyCount = 0;
                for (const ColumnDef& other: createTable.columns) {
                    if (other.primaryKey) {
                        ++columnKeyCount;
                    }
                }
                // A table spelling a second key, on another column or on the table, is one SQLite
                // refuses outright — no column of it is the rowid.
                return columnKeyCount == 1 && createTable.primaryKeys.empty() &&
                       column.primaryKeySortDirection != SortDirection::desc;
            }
            if (!columnAloneInTableKeyIsRowidAlias(createTable, column)) {
                return false;
            }
            const TablePrimaryKey& primaryKey = createTable.primaryKeys.front();
            return primaryKey.columns.size() == 1 &&
                   normalizeSqlName(primaryKey.columns.front().name) == normalizeSqlName(column.name);
        }

        /**
         *  Whether `column` is declared `ANY`. SQLite takes the name in every quoting it takes an
         *  identifier in — `"ANY"`, `[ANY]`, `` `ANY` `` and `'ANY'` are all accepted in a STRICT
         *  table — and in any case, while `ANY(10)` and `COMPANY` are refused there, so the name
         *  is matched whole rather than as the affinity rule matches its substrings.
         */
        bool columnTypeIsAny(const ColumnDef& column) {
            return normalizeSqlName(column.typeName) == "any";
        }

        /**
         *  Whether SQLite gives a column declared `typeName` NUMERIC affinity: the last of the five
         *  rules of https://sqlite.org/datatype3.html#determination_of_column_affinity, taken by
         *  every non-empty name holding none of `INT`, `CHAR`, `CLOB`, `TEXT`, `BLOB`, `REAL`,
         *  `FLOA` or `DOUB` — NUMERIC and DECIMAL(10, 2), but also DATE, DATETIME, BOOLEAN and
         *  STRING.
         */
        bool typeNameHasNumericAffinity(std::string_view typeName) {
            const std::string lower = toLowerAscii(typeName);
            if (lower.empty()) {
                return false;
            }
            for (std::string_view other: {"int", "char", "clob", "text", "blob", "real", "floa", "doub"}) {
                if (lower.find(other) != std::string::npos) {
                    return false;
                }
            }
            return true;
        }

    }  // namespace

    bool columnAloneInTableKeyIsRowidAlias(const CreateTableNode& createTable, const ColumnDef& column) {
        if (createTable.withoutRowid) {
            return false;
        }
        if (normalizeSqlName(column.typeName) != "integer") {
            return false;
        }
        for (const ColumnDef& other: createTable.columns) {
            if (other.primaryKey) {
                return false;
            }
        }
        return createTable.primaryKeys.size() == 1;
    }

    std::string sqliteColumnTypeToCpp(const CreateTableNode& createTable, const ColumnDef& column) {
        if (createTable.strict && columnTypeIsAny(column)) {
            return "std::vector<char>";
        }
        return column.typeName.empty() ? "std::vector<char>" : sqliteTypeToCpp(column.typeName);
    }

    std::optional<CodegenWarning> anyColumnTypeWarning(const CreateTableNode& createTable, const ColumnDef& column) {
        if (!columnTypeIsAny(column)) {
            return std::nullopt;
        }
        const std::string columnName = stripIdentifierQuotes(column.name);
        std::string message = "column `" + columnName + "` is declared ANY";
        if (createTable.strict) {
            message += ", which in a STRICT table holds a value of any storage class and stores it as it came. "
                       "sqlite_orm has no type that carries a storage class, so the column is mapped to "
                       "std::vector<char>, whose extractor reads every one of them rather than zeroing the ones it "
                       "cannot use: a stored INTEGER or REAL comes back as the bytes of the text SQLite renders it "
                       "as — a REAL keeps 15 significant digits that way, so 1.0/3 reads back as `0.333333333333333` "
                       "— and a value written back through the member is stored as a BLOB, whatever it was before";
        } else {
            message += ", which is a datatype of STRICT tables only: this table is not STRICT, so SQLite reads ANY as "
                       "a type name it does not know and gives the column NUMERIC affinity, which is why the column "
                       "is mapped to double. Affinity is not a constraint — text NUMERIC affinity cannot convert is "
                       "still stored as text, and `'x'` in this column reads back through the member as 0";
        }
        if (!column.typeNameLocation) {
            return CodegenWarning{std::move(message)};
        }
        return CodegenWarning{std::move(message), *column.typeNameLocation, underlineLengthOf(column.typeName)};
    }

    std::optional<CodegenWarning> numericColumnTypeWarning(const CreateTableNode& createTable,
                                                           const ColumnDef& column) {
        // ANY has a report of its own, and a column mapped to anything but `double` — the `bool`
        // of a BOOLEAN, declared INTEGER — is declared with an affinity that stores what NUMERIC
        // does: the two differ only in a CAST.
        if (columnTypeIsAny(column) || !typeNameHasNumericAffinity(column.typeName) ||
            sqliteColumnTypeToCpp(createTable, column) != "double") {
            return std::nullopt;
        }
        std::string message = "column `" + stripIdentifierQuotes(column.name) + "` is declared " + column.typeName +
                              ", which SQLite gives NUMERIC affinity, and sqlite_orm has no member type it declares "
                              "a NUMERIC column with: the column is mapped to double, so a table `sync_schema()` "
                              "creates declares it REAL, and a whole number stored there is kept as a REAL (1 is "
                              "stored as 1.0) where this column keeps an INTEGER. A table that already exists keeps "
                              "its NUMERIC column — `sync_schema()` does not compare column types";
        if (!column.typeNameLocation) {
            return CodegenWarning{std::move(message)};
        }
        return CodegenWarning{std::move(message), *column.typeNameLocation, underlineLengthOf(column.typeName)};
    }

    bool columnMemberIsNullable(const CreateTableNode& createTable, const ColumnDef& column) {
        if (column.notNull) {
            return false;
        }
        if (!createTable.withoutRowid && !createTable.strict) {
            return true;
        }
        if (!columnIsInPrimaryKey(createTable, column)) {
            return true;
        }
        // A WITHOUT ROWID table makes every column of its key NOT NULL. A STRICT table does the
        // same, except for the rowid alias: there SQLite keeps turning an inserted NULL into the
        // next rowid, and reports `notnull = 0`.
        return createTable.strict && columnIsRowidAlias(createTable, column);
    }

    std::vector<SourceTableColumn> sourceTableColumnsFromCreateTable(const CreateTableNode& createTable) {
        std::vector<SourceTableColumn> columns;
        for (const ColumnDef& column: createTable.columns) {
            const auto cppType = sqliteColumnTypeToCpp(createTable, column);
            const bool nullable = columnMemberIsNullable(createTable, column);
            // The expression is what makes a column generated; `generatedStorage` only tells
            // VIRTUAL from STORED, and stays `none` for the bare `AS (...)` spelling SQLite
            // documents as the default.
            const bool generated = column.generatedExpression != nullptr;
            columns.push_back(SourceTableColumn{stripIdentifierQuotes(column.name),
                                                cppType,
                                                nullable,
                                                generated,
                                                primaryKeyTermsOfColumn(createTable, column)});
        }
        return columns;
    }

}  // namespace sqlite2orm
