#include "codegen_utils.h"
#include "constant_nullness.h"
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
         *  The reason a DEFAULT `insert()` leaves to a key column is reported with: by what the
         *  DEFAULT gives as to NULL and, where it may give NULL, by whether SQLite enforces NOT
         *  NULL on the key — just where the member is no optional, which sqlite_orm declares NOT
         *  NULL in turn. `composite` tells a column of a table-level key over more columns than one.
         */
        KeyMemberLeftOutReason
        defaultValueReason(const CreateTableNode& createTable, const ColumnDef& column, bool composite) {
            const ConstantNullness nullness = constantNullness(*column.defaultValue);
            if (nullness == ConstantNullness::notNull) {
                return composite ? KeyMemberLeftOutReason::compositeKeyDefaultValue
                                 : KeyMemberLeftOutReason::defaultValue;
            }
            const bool stored = columnMemberIsNullable(createTable, column);
            if (nullness == ConstantNullness::null) {
                if (composite) {
                    return stored ? KeyMemberLeftOutReason::compositeKeyNullDefaultStored
                                  : KeyMemberLeftOutReason::compositeKeyNullDefaultRefused;
                }
                return stored ? KeyMemberLeftOutReason::nullDefaultStored : KeyMemberLeftOutReason::nullDefaultRefused;
            }
            if (composite) {
                return stored ? KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullStored
                              : KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullRefused;
            }
            return stored ? KeyMemberLeftOutReason::defaultValueOrNullStored
                          : KeyMemberLeftOutReason::defaultValueOrNullRefused;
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

    std::string keyMemberLeftOutByInsertText(std::string_view columnName,
                                             KeyMemberLeftOutReason reason,
                                             bool aliasInCreatedDatabase) {
        const std::string column(columnName);
        if (reason == KeyMemberLeftOutReason::tableKeyNullStored ||
            reason == KeyMemberLeftOutReason::tableKeyNullRefused) {
            std::string text = "sqlite_orm takes the column of a table-level primary_key() over one column of a rowid "
                               "table for one SQLite fills in itself whatever the type of its member, so `insert()` "
                               "leaves the member of '" +
                               column +
                               "' out of the row it writes, and compiles, where a column-level primary_key() over the "
                               "same member does not: ";
            if (reason == KeyMemberLeftOutReason::tableKeyNullStored) {
                text += "in the database the header was generated from and in one created from the generated code "
                        "alike, that INSERT stores NULL rather than the member's value, and SQLite takes every such "
                        "row, as a key that is no rowid alias holds NULL as often as it is given. ";
            } else {
                text += "in the database the header was generated from and in one created from the generated code "
                        "alike, that INSERT is refused from the first row on (\"NOT NULL constraint failed\"): "
                        "SQLite enforces NOT NULL on the key where it is declared or implied by STRICT, and "
                        "sqlite_orm declares it NOT NULL for the member, which is no optional, in the table it "
                        "creates. ";
            }
            text += "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
            return text;
        }
        if (reason == KeyMemberLeftOutReason::compositeKeyDefaultValue ||
            reason == KeyMemberLeftOutReason::compositeKeyNullDefaultStored ||
            reason == KeyMemberLeftOutReason::compositeKeyNullDefaultRefused ||
            reason == KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullStored ||
            reason == KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullRefused) {
            std::string text = "sqlite_orm takes every column of a table-level primary_key() that has a DEFAULT for "
                               "one SQLite fills in itself, whatever the type of its member and in a rowid table and "
                               "a WITHOUT ROWID one alike, so `insert()` leaves the member of '" +
                               column + "' out of the row it writes";
            if (reason == KeyMemberLeftOutReason::compositeKeyDefaultValue) {
                text += ": in the database the header was generated from and in one created from the generated "
                        "code alike, that INSERT stores the column's DEFAULT rather than the member's value, and a "
                        "row whose other key columns repeat those of a row stored that way is refused as a repeat "
                        "of the key (\"UNIQUE constraint failed\"). ";
            } else if (reason == KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullStored ||
                       reason == KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullRefused) {
                text += ": in the database the header was generated from and in one created from the generated "
                        "code alike, that INSERT stores what the column's DEFAULT gives rather than the member's "
                        "value, which is not told before it runs. A row whose other key columns repeat those of a "
                        "row that got the same value is refused as a repeat of the key (\"UNIQUE constraint "
                        "failed\"), and where the DEFAULT gives NULL, ";
                if (reason == KeyMemberLeftOutReason::compositeKeyDefaultValueOrNullStored) {
                    text += "SQLite takes every such row, as a key of a rowid table holds NULL as often as it is "
                            "given. ";
                } else {
                    text += "the INSERT is refused (\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on "
                            "the key where it is declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm "
                            "declares it NOT NULL for the member, which is no optional, in the table it creates. ";
                }
            } else if (reason == KeyMemberLeftOutReason::compositeKeyNullDefaultStored) {
                text += ", and the DEFAULT here is NULL: in the database the header was generated from and in one "
                        "created from the generated code alike, that INSERT stores NULL rather than the member's "
                        "value, and SQLite takes every such row, as a key of a rowid table holds NULL as often as "
                        "it is given. ";
            } else {
                text += ", and the DEFAULT here is NULL: in the database the header was generated from and in one "
                        "created from the generated code alike, that INSERT is refused from the first row on "
                        "(\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on the key where it is declared "
                        "or implied by WITHOUT ROWID or STRICT, and sqlite_orm declares it NOT NULL for the member, "
                        "which is no optional, in the table it creates. ";
            }
            text += "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
            return text;
        }
        std::string text = "sqlite_orm takes the column of a key over one column with ";
        if (reason == KeyMemberLeftOutReason::integralMember) {
            text += "an integral member for the rowid alias, so `insert()` leaves the member of '" + column +
                    "' out of the row it writes: in the database the header was generated from, that INSERT "
                    "stores what SQLite gives a column left out — NULL, or the column's DEFAULT — rather than the "
                    "member's value, or is refused where SQLite enforces NOT NULL on the column, whether declared "
                    "or implied by STRICT, ";
            if (aliasInCreatedDatabase) {
                text += "and in a database created from the generated code it stores the next rowid in '" + column +
                        "' instead, NOT NULL or not. ";
            } else {
                text += "and a database created from the generated code answers it the same way. ";
            }
        } else if (reason == KeyMemberLeftOutReason::defaultValue) {
            text += "a DEFAULT for one SQLite fills in itself, so `insert()` leaves the member of '" + column +
                    "' out of the row it writes: in the database the header was generated from and in one created "
                    "from the generated code alike, that INSERT stores the column's DEFAULT rather than the "
                    "member's value, and every row after the first that gets the same DEFAULT is refused as a "
                    "repeat of the key (\"UNIQUE constraint failed\"). ";
        } else if (reason == KeyMemberLeftOutReason::defaultValueOrNullStored ||
                   reason == KeyMemberLeftOutReason::defaultValueOrNullRefused) {
            text += "a DEFAULT for one SQLite fills in itself, so `insert()` leaves the member of '" + column +
                    "' out of the row it writes: in the database the header was generated from and in one created "
                    "from the generated code alike, that INSERT stores what the column's DEFAULT gives rather than "
                    "the member's value, which is not told before it runs. A row that gets a value a row before it "
                    "got is refused as a repeat of the key (\"UNIQUE constraint failed\"), and where the DEFAULT "
                    "gives NULL, ";
            if (reason == KeyMemberLeftOutReason::defaultValueOrNullStored) {
                text += "SQLite takes every such row, as a key that is no rowid alias holds NULL as often as it is "
                        "given. ";
            } else {
                text += "the INSERT is refused (\"NOT NULL constraint failed\"): SQLite enforces NOT NULL on the "
                        "key where it is declared or implied by WITHOUT ROWID or STRICT, and sqlite_orm declares it "
                        "NOT NULL for the member, which is no optional, in the table it creates. ";
            }
        } else {
            text += "a DEFAULT for one SQLite fills in itself, so `insert()` leaves the member of '" + column +
                    "' out of the row it writes, and the DEFAULT here is NULL: ";
            if (reason == KeyMemberLeftOutReason::nullDefaultStored) {
                text += "in the database the header was generated from and in one created from the generated code "
                        "alike, that INSERT stores NULL rather than the member's value, and SQLite takes every such "
                        "row, as a key that is no rowid alias holds NULL as often as it is given. ";
            } else {
                text += "in the database the header was generated from and in one created from the generated code "
                        "alike, that INSERT is refused from the first row on (\"NOT NULL constraint failed\"): "
                        "SQLite enforces NOT NULL on the key where it is declared or implied by WITHOUT ROWID or "
                        "STRICT, and sqlite_orm declares it NOT NULL for the member, which is no optional, in the "
                        "table it creates. ";
            }
        }
        text += "`replace()` and `insert(into<T>(), columns(...), values(...))` write the member's value as given";
        return text;
    }

    std::optional<CodegenWarning> integralKeyMemberWarning(const CreateTableNode& createTable,
                                                           const ColumnDef& column) {
        if (createTable.withoutRowid || columnIsRowidAlias(createTable, column)) {
            return std::nullopt;
        }
        const bool declaredInteger = normalizeSqlName(column.typeName) == "integer";
        if (declaredInteger && !column.primaryKey) {
            // A table-level key over one INTEGER column is the alias; one that is not reached the
            // generated code over one column by naming it more than once, and that is reported by
            // the warning about the repeat.
            return std::nullopt;
        }
        const std::string cppType = sqliteColumnTypeToCpp(createTable, column);
        if (cppType != "int64_t" && cppType != "bool") {
            return std::nullopt;
        }
        const std::string columnName = stripIdentifierQuotes(column.name);
        const bool aliasInCreatedDatabase = !declaredInteger && column.primaryKeySortDirection != SortDirection::desc;
        std::string message = "column '" + columnName + "' is declared " + column.typeName +
                              " and the generated key is over this column alone";
        if (aliasInCreatedDatabase) {
            message +=
                ", and SQLite makes the column of such a key the rowid alias only when its declared type is INTEGER "
                "exactly, so here it is an ordinary column. The generated member is " +
                cppType +
                ", which sqlite_orm declares INTEGER, so in a database created from the generated code the same key "
                "makes '" +
                columnName +
                "' the rowid alias, which refuses a value that is not an integer (\"datatype mismatch\") rather "
                "than storing it as it came. ";
        } else {
            message += ", spelled DESC on the column, which keeps it an ordinary column rather than the rowid alias "
                       "here and in a database created from the generated code alike. The generated member is " +
                       cppType + ". ";
        }
        message +=
            keyMemberLeftOutByInsertText(columnName, KeyMemberLeftOutReason::integralMember, aliasInCreatedDatabase);
        if (!column.typeNameLocation) {
            return CodegenWarning{std::move(message)};
        }
        return CodegenWarning{std::move(message), *column.typeNameLocation, underlineLengthOf(column.typeName)};
    }

    std::optional<CodegenWarning>
    defaultKeyMemberWarning(const CreateTableNode& createTable, const ColumnDef& column, bool keyGeneratedOnColumn) {
        if (createTable.withoutRowid && keyGeneratedOnColumn) {
            // A WITHOUT ROWID table has no alias for sqlite_orm to make room for: it writes the
            // member of a column-level key, DEFAULT or not, and leaves out only the columns of a
            // table-level one that have a DEFAULT.
            return std::nullopt;
        }
        const std::string cppType = sqliteColumnTypeToCpp(createTable, column);
        if (cppType == "int64_t" || cppType == "bool") {
            // Left out for the integral member already, and reported as such.
            return std::nullopt;
        }
        const KeyMemberLeftOutReason reason = defaultValueReason(createTable, column, false);
        const std::string columnName = stripIdentifierQuotes(column.name);
        std::string message = "column '" + columnName +
                              "' declares a DEFAULT and the generated key is over this column alone. The generated "
                              "member is " +
                              cppType + ". " + keyMemberLeftOutByInsertText(columnName, reason, false);
        return sourceSpanWarning(std::move(message), *column.defaultValue);
    }

    std::optional<CodegenWarning> tableKeyMemberWarning(const CreateTableNode& createTable, const ColumnDef& column) {
        if (createTable.withoutRowid || column.defaultValue) {
            return std::nullopt;
        }
        const std::string cppType = sqliteColumnTypeToCpp(createTable, column);
        if (cppType == "int64_t" || cppType == "bool") {
            return std::nullopt;
        }
        const KeyMemberLeftOutReason reason = columnMemberIsNullable(createTable, column)
                                                  ? KeyMemberLeftOutReason::tableKeyNullStored
                                                  : KeyMemberLeftOutReason::tableKeyNullRefused;
        const std::string columnName = stripIdentifierQuotes(column.name);
        std::string message = "column '" + columnName +
                              "' is the only column of the generated table-level key. The generated member is " +
                              cppType + ". " + keyMemberLeftOutByInsertText(columnName, reason, false);
        return sourceSpanWarning(std::move(message), column.nameSpan);
    }

    CodegenWarning compositeKeyDefaultMemberWarning(const CreateTableNode& createTable, const ColumnDef& column) {
        const KeyMemberLeftOutReason reason = defaultValueReason(createTable, column, true);
        const std::string columnName = stripIdentifierQuotes(column.name);
        std::string message = "column '" + columnName +
                              "' declares a DEFAULT and is one of the columns of the generated table-level key. The "
                              "generated member is " +
                              sqliteColumnTypeToCpp(createTable, column) + ". " +
                              keyMemberLeftOutByInsertText(columnName, reason, false);
        return sourceSpanWarning(std::move(message), *column.defaultValue);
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
        if (columnTypeIsAny(column) || typeNameAffinity(column.typeName) != TypeAffinity::numeric ||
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
                                                primaryKeyTermsOfColumn(createTable, column),
                                                columnIsRowidAlias(createTable, column)});
        }
        return columns;
    }

    std::string sourceColumnFieldCppType(const SourceTableColumn& column) {
        return column.nullable ? "std::optional<" + column.cppType + ">" : column.cppType;
    }

}  // namespace sqlite2orm
