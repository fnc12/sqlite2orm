#pragma once

#include <sqlite2orm/ast.h>
#include <sqlite2orm/codegen_policy.h>
#include <sqlite2orm/codegen_result.h>

#include "cte_body_literal_arms.h"
#include "row_id_read_log.h"
#include "spanned_code.h"
#include "sql_identifier_less.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace sqlite2orm {

    struct TableAliasInfo {
        std::string ormAliasType;
        std::string baseStructName;
        /**
         *  The table the aliased source reads, as the FROM wrote it. An FTS5 table's hidden column
         *  is named after the table, not after the alias, so `docs MATCH …` over `FROM docs d`
         *  is that column of `d`, while `d MATCH …` names no column at all.
         */
        std::string tableName;
    };

    /**
     *  An aliased source of the FROM at hand: the source itself, its alias as written and the
     *  recordset it is read through. Every source keeps its own, even where its alias names the
     *  same as one before it in another spelling — `FROM users AS u, orders AS U` reads two
     *  recordsets, `alias_a<Users>` and `alias_b<Orders>`, and SQLite takes that FROM.
     */
    struct FromSourceAlias {
        const FromTableClause* source = nullptr;
        std::string alias;
        TableAliasInfo info;
    };

    /**
     *  `AS x` of the UPDATE or DELETE being generated: the alias as written, the table it names and
     *  the struct of that table. sqlite_orm takes no alias in `update_all` and `remove_all`, so
     *  `x.col` is written a member of the table's struct, and every subquery of the statement reaches
     *  the alias as SQLite resolves it there — `DELETE FROM users AS u WHERE EXISTS (SELECT 1 FROM
     *  users AS v WHERE v.id = u.id)` compares the inner row with the row being deleted.
     */
    struct StatementTableAlias {
        std::string alias;
        std::string tableName;
        std::string structName;
    };

    /**
     *  A source of a select's FROM as a column naming no table is written a member of it: the
     *  struct the member is taken from, and the alias it is read through where the source carries
     *  one. A CTE is a source of its own columns, which are written columns of the CTE: the
     *  struct name is the CTE's typedef then, and `cteTableKey` the CTE's normalized name. A
     *  derived table and a table-valued function are no such source and stand here with an empty
     *  struct name. `sqlAlias` is the alias the FROM wrote for the source, the one name a column
     *  qualified with it reaches the source by.
     */
    struct ColumnSource {
        std::string structName;
        std::optional<TableAliasInfo> alias;
        std::optional<std::string> cteTableKey;
        std::optional<std::string> sqlAlias;
    };

    /**
     *  What a column reference naming no table is resolved against in one query: the struct the
     *  emitter writes it a member of, the alias or the CTE that struct is read through, and the
     *  tables the query's FROM names. An expression subquery keeps one of these for every
     *  statement enclosing it, because SQLite resolves such a name in the innermost query whose
     *  FROM declares it: `UPDATE t SET b = (SELECT x FROM u WHERE y = a)` reads `a` of the row of
     *  `t` being updated when `u` declares no column `a`.
     */
    struct ColumnNameScope {
        std::string structName;
        std::optional<TableAliasInfo> implicitSourceAlias;
        std::optional<std::string> implicitSingleSourceCteTypedef;
        std::optional<std::string> implicitCteFromTableKeyNorm;
        /**
         *  The tables the query's FROM names, in order, with an empty name standing for a source no
         *  schema table answers for — a CTE, a derived table, a table-valued function. Nothing
         *  where the query is no SELECT: the statement reads the one table behind `structName`.
         */
        std::optional<std::vector<std::string>> sourceTables;
        /** The same sources as `CodeGeneratorContext::selectColumnSources` holds them. */
        std::optional<std::vector<ColumnSource>> columnSources;
        /**
         *  The names the query's FROM gives its sources and the aliases they are read through, as
         *  the `CodeGeneratorContext` members of the same names hold them: a column a subquery
         *  qualifies with one of them is a correlated reference to that query's row.
         */
        SqlNameMap<std::string> fromTableAliasToStructName;
        SqlNameMap<TableAliasInfo> activeTableAliases;
        std::vector<FromSourceAlias> fromSourceAliases;
        std::vector<std::string> sourcesWrittenWithoutAlias;
        /** The `RowIdReadLog` level of the query, 0 where it opened none. */
        size_t queryLevel = 0;
    };

    /**
     *  A literal generated as an infinity inside an expression sqlite_orm writes into the DDL of a
     *  schema object. sqlite_orm has no DDL spelling for the value, so the generator owning the
     *  clause warns about it, naming the literal and underlining the SQL it was written as.
     */
    struct DdlInfinityLiteral {
        /** The literal the way SQLite spells it, digit separators gone. */
        std::string literal;
        /** The SQL the literal was written as, for the underline of the warning about it. */
        SourceSpan span;
    };

    /** A column of a known CREATE TABLE (or view), used to infer view struct field types. */
    struct SourceTableColumn {
        std::string sqlName;
        std::string cppType;
        bool nullable = false;
        /** A generated column, which SQLite computes and an INSERT never supplies a value for. */
        bool generated = false;
        /**
         *  How many terms of the table's PRIMARY KEY name this column: one for a key spelled on the
         *  column, and a table-level `PRIMARY KEY(a, a)` names `a` twice — SQLite counts that a key
         *  of two columns on a rowid table, while a WITHOUT ROWID table drops the repeat and keys
         *  on `a` alone.
         */
        int primaryKeyTerms = 0;
        /** The rowid alias of its table, the column SQLite stores the row id itself in. */
        bool rowidAlias = false;
    };

    struct Cpp20TableAliasDeclaration {
        std::string variableName;
        std::string baseStructName;
        std::string sqlAlias;
    };

    /** A user-defined / extension function referenced in a statement, turned into a func<>() call. */
    struct CustomFunctionUse {
        std::string sqlName;  // SQL name, unquoted, e.g. "morton_encode"
        std::string structName;  // C++ struct name, e.g. "MortonEncode"
        std::vector<std::string> argTypes;  // best-effort C++ type per argument
        std::vector<std::string> argNames;  // parameter names (column name when known, else argN)
        std::string returnType = "int";  // best-effort result type

        bool operator==(const CustomFunctionUse&) const = default;
    };

    /**
     *  What a column name written in a clause expression of a CREATE TABLE stands for, which is
     *  not the same in every clause a table declaration can carry.
     */
    enum class ClauseColumnRule {
        /**
         *  A generated column, and a CHECK of a WITHOUT ROWID table: the name is a column of that
         *  table, and a double-quoted name the table declares no column of is a string literal
         *  instead — SQLite's double-quoted string misfeature, which makes it take the statement.
         *  A name written any other way is a column and nothing else, and SQLite refuses the
         *  statement over one it cannot resolve ("no such column: zz").
         */
        columnOrDoubleQuotedString,
        /**
         *  A CHECK of a rowid table, the one clause of a table declaration that resolves a name the
         *  table declares no column of: `rowid`, `oid` and `_rowid_` are its implicit row id there,
         *  in every spelling — so the double-quoted misfeature above does not reach them, and
         *  sqlite_orm has no member to write one as either (see `isImplicitRowIdName`).
         */
        columnOrRowIdOrDoubleQuotedString,
        /**
         *  A parenthesized DEFAULT, whose value has to be constant: SQLite refuses a column
         *  reference there in every spelling, the double-quoted one included ("default value of
         *  column [v] is not constant"), and `default_value()` takes a value and not a member.
         */
        noColumn,
    };

    /** Where a placeholder a generator produced stands in the code the statement generates. */
    enum class PlaceholderSlot {
        /** The whole code of the statement: a `/*` … `*\/` line of its own, which compiles. */
        statement,
        /** Inside the code of something larger, where a comment is not an expression. */
        expression,
    };

    /**
     *  Where the two journals of a generation stood when a generator started, so that it can report
     *  or drop exactly what it recorded. The two are taken and passed together — a bare `size_t`
     *  for each reads the same at a call site, and the one mistake that makes is silent: a
     *  statement kept that should have been dropped, or dropped that should have been kept.
     */
    struct GenerationMarks {
        /** Where `CodeGeneratorContext::comments` stood. */
        size_t comments = 0;
        /** Where `CodeGeneratorContext::generatedPlaceholders` stood. */
        size_t placeholders = 0;
    };

    class CodeGeneratorContext {
      public:
        std::string structName = "User";
        const CodeGenPolicy* codeGenPolicy = nullptr;

        int nextDecisionPointId = 1;
        std::vector<std::string> accumulatedErrors;
        /**
         *  Set while generating an expression the statement only stores the text of: a column
         *  DEFAULT, a CHECK, a view or a trigger body. SQLite raises `hex literal too big` in
         *  `codeInteger()`, when it compiles an expression, so such a statement is accepted with
         *  a hex literal no compiled expression may hold — and that C++ cannot spell either.
         */
        bool storedExpression = false;
        /**
         *  The hex literals past the int64 range met since the last `generateStoredExpression()`,
         *  as SQLite names them. The generator that owns the clause leaves it out of the generated
         *  code with a warning instead of failing the whole statement.
         */
        std::vector<std::string> storedHexLiteralsTooBig;
        /**
         *  Set while generating an expression sqlite_orm writes into a DDL statement as text
         *  instead of binding it: a column DEFAULT or CHECK, a generated column, an indexed column
         *  or the WHERE of a partial index, a trigger and a view. It is a wider scope than
         *  `storedExpression`, which says that SQLite itself only stores the clause; here it is
         *  sqlite_orm that has to spell the value out, and a value it spells wrong reaches SQLite
         *  as the text of the schema rather than as a bound parameter.
         */
        bool ddlSerializedExpression = false;
        /**
         *  The non-empty BLOB literals met since the last reset while `ddlSerializedExpression`
         *  was set, as they are written in the SQL. `field_printer<std::vector<char>>` prints a
         *  blob as its raw bytes rather than as their hex digits, and the serializer wraps that in
         *  `x'…'`: the DDL SQLite is handed therefore holds a different value where every byte of
         *  the blob is a hex digit, and an unrecognized token where one is not. The generator that
         *  owns the clause reads this and leaves the clause out instead of writing a schema that
         *  cannot be created.
         */
        std::vector<std::string> ddlBlobLiterals;
        /**
         *  Set once an emitter has written `std::numeric_limits<double>::infinity()` for a literal
         *  C++ has no floating literal for. The type of the node does not say it — `9e999` and
         *  `1e300` are both real literals — so the emitter answers here, and the generator of a
         *  whole header reads it to take `<limits>` along.
         *  Unlike the fields around it this one outlives `resetForGeneration()` on purpose: the
         *  header is read once every statement of a schema has been generated, so clearing it per
         *  statement would drop the include of every schema whose infinity is not in the last one.
         */
        bool spelledInfinity = false;
        /**
         *  The infinities met since the last clear while `ddlSerializedExpression` was set. The
         *  generator that owns the clause reads them right after and warns about each: the
         *  generated code stays as it is — the value is the one the SQL names, and C++ spells it —
         *  but the schema it builds does not survive `sync_schema()`.
         */
        std::vector<DdlInfinityLiteral> ddlInfinityLiterals;
        /**
         *  The expressions emitted since the last reset whose sqlite_orm type has no default
         *  constructor, named as SQLite spells them. `make_trigger()` keeps a trigger's WHEN
         *  expression in an `optional_container`, which default-constructs the expression before
         *  assigning it, so a WHEN clause built from any of these does not compile at all. The
         *  trigger generator clears this around the WHEN clause and warns about what it finds.
         */
        std::vector<std::string> formsWithoutDefaultConstructor;
        /**
         *  The comments explaining the generated forms met since the last reset, in the order they
         *  were recorded and a form met twice recorded twice — the readers (`takeCommentsSince`
         *  and `commentsRecordedSince`) are what deduplicate, so that each of them answers with
         *  the distinct comments of its own stretch of the generation. A comment anchored at the
         *  SQL it explains is recorded with that anchor, and the readers dedupe by message, so the
         *  one a stretch reports underlines the first place the form was met there.
         *  A comment belongs to the statement whose body the expression was generated in, and
         *  an expression is generated from every clause there is — a CHECK, a column DEFAULT, a
         *  view body, a trigger WHEN, a subquery, a CTE — so the clause generators would each have
         *  to carry the list up by hand to keep it. They do not have to: the generator records the
         *  comment here, and the statement-level entry points (`CodeGenerator::generate`,
         *  `createTableParts`, `createViewParts`) take what was recorded since they started into
         *  their result.
         */
        std::vector<CodegenComment> comments;
        /**
         *  The placeholders generation has produced since the last reset, in the order they were
         *  produced, each saying where it stands. A statement whose whole code is a placeholder
         *  reads as a comment line and compiles; one standing inside the code of something larger
         *  — `storage.select(as<XAlias>(/*` … `*\/))` — is a comment where C++ expects an
         *  expression, so the statement holding it cannot be generated at all. Only
         *  `unsupportedPlaceholder` and `unsupportedStatementPlaceholder` record here, which is
         *  what keeps the journal complete.
         */
        std::vector<PlaceholderSlot> generatedPlaceholders;
        /**
         *  The tables of the current batch that cannot be mapped at all — a STORED generated
         *  column holding such a hex literal leaves the whole table out, because a column that
         *  lost its `as(...)` would be an ordinary column. sqlite_orm cannot reference a type it
         *  does not map, so a foreign key naming one of these is left out too. Normalized names,
         *  filled by whoever assembles a whole schema.
         */
        std::set<std::string> ungeneratableTables;
        /**
         *  The `ungeneratableTables` entries that name a view rather than a table. A view left out
         *  of the storage is a name sqlite_orm has no type for exactly as an ungeneratable table
         *  is, so it joins them; this set only tells the two apart when a warning names the kind.
         */
        std::set<std::string> ungeneratableViews;
        /**
         *  The `ungeneratableTables` entries the statement being generated has turned into a
         *  struct name. Every table reference reaches its struct through `structNameForTable()`,
         *  so however deeply a reference is nested — a subquery in a WHERE, a trigger WHEN clause,
         *  a CTE — it is recorded here, and the caller leaves the whole statement out.
         */
        std::set<std::string> referencedUngeneratableTables;
        /**
         *  Every name the schema being generated creates a table, a virtual table or a view by,
         *  normalized; an empty optional when the whole schema is not known — a lone statement
         *  generated by itself carries no list of its neighbours. SQLite resolves a foreign key
         *  only when enforcement is on, so `CREATE TABLE t (a REFERENCES o(x))` is stored whether
         *  or not `o` exists, and a name the schema never creates has no struct behind it exactly
         *  as an ungeneratable table has none. Filled by whoever assembles a whole schema.
         */
        std::optional<std::set<std::string>> schemaObjectNames;
        /**
         *  The virtual tables of the batch being generated, normalized. A virtual table gets a
         *  struct and a `make_virtual_table`, but no storage of a plain schema holds it, so
         *  sqlite_orm cannot resolve a foreign key into it: for a foreign key it is a table that is
         *  not generated. A schema read from a database marks its virtual tables ungeneratable
         *  instead and leaves this empty.
         */
        std::set<std::string> virtualTableNames;
        std::map<std::string, std::string> columnTypes;
        SqlNameMap<std::string> fromTableAliasToStructName;
        SqlNameMap<TableAliasInfo> activeTableAliases;
        /** The aliased sources of the FROM at hand in the order it lists them, one entry each. */
        std::vector<FromSourceAlias> fromSourceAliases;
        std::optional<StatementTableAlias> statementTableAlias;
        /**
         *  The table the UPDATE or DELETE being generated writes, as the statement names it. A
         *  subquery reading that table under an alias only reaches the row being changed by this
         *  name where the statement writes no alias of its own.
         */
        std::optional<std::string> statementTableName;
        int nextAliasLetter = 0;
        std::map<std::string, std::string> activeCteTypedefByTableKey;
        std::map<std::string, std::string> cteBaseStructByKey;
        /** CTE key (normalized) → explicit SQL column names from the CTE definition. */
        std::map<std::string, std::vector<std::string>> cteColumnNamesByTableKey;
        /**
         *  CTE key (normalized) → the normalized names of the columns the CTE's rows carry, as far
         *  as they are known: its column list, or else the names the result columns of its driving SELECT
         *  give, an alias before the column a result reads, and a `*` the columns of the tables and
         *  the CTEs it reads where the batch says them, a repeated name renamed as SQLite renames it
         *  (`id`, `id:1`). Any other `*` (over a view, a subquery) or an unnamed expression adds nothing.
         */
        std::map<std::string, std::vector<std::string>> cteResultColumnNamesByTableKey;
        /**
         *  The normalized keys of the CTEs `cteResultColumnNamesByTableKey` names every column of:
         *  the ones with a column list, and the ones whose driving SELECT has neither an unnamed
         *  expression nor a `*` over a source the batch does not say the columns of among its
         *  result columns — unless its column list repeats a name.
         */
        std::set<std::string> cteKeysNamingEveryColumn;
        std::optional<std::string> implicitSingleSourceCteTypedef;
        std::optional<std::string> implicitCteFromTableKeyNorm;
        std::map<std::string, std::string> activeSelectColumnAliases;
        std::map<std::string, std::string> activeSelectColumnAliasCpp20Vars;
        std::optional<std::string> columnAliasStyleOverride;

        /** Normalized table/view name → columns; filled from CREATE TABLE statements seen in this batch. */
        std::map<std::string, std::vector<SourceTableColumn>> sourceTableColumnsByNormalizedName;
        /**
         *  Normalized names of the known sources a qualified `rowid` does not reach: WITHOUT ROWID
         *  tables and views. sqlite3 3.51 resolves `u.rowid` over `FROM users AS u, w AS U` to
         *  `users` when `w` is either, and refuses it as ambiguous over two rowid tables.
         */
        std::set<std::string> sourceTablesWithoutRowid;

        /**
         *  Columns of the table whose own constraints are being generated: normalized SQL name →
         *  the member the column's declaration produced. SQLite matches a column name written in a
         *  table or column constraint against the declarations ignoring case and quotes, while the
         *  member it has to be written as is named after the declaration — so `PRIMARY KEY(ID)` over
         *  a column declared `"Id"` is the member `Id`. Filled for one CREATE TABLE and empty
         *  everywhere else: a CHECK constraint and a generated column are the only expressions a
         *  table declaration holds, and SQLite forbids a subquery in either, so every column
         *  reference under one is a column of that very table.
         */
        std::map<std::string, std::string> constraintColumnMemberByNormalizedName;

        /** Normalized name of the table those columns belong to; empty outside a CREATE TABLE. */
        std::string constraintColumnTableNameNormalized;

        /**
         *  Names a column reference inside a clause expression of that table — a CHECK, a generated
         *  column, a DEFAULT — that no member may be written from: one the table declares no column
         *  of, or any one at all where the clause is a DEFAULT. The expression is generated by a
         *  walk with no way to report a failure, so `clauseColumnMember` records the name here
         *  instead; the one site that generates such an expression takes them with
         *  `takeRefusedClauseColumns()` and answers with a diagnostic rather than with the clause.
         */
        std::vector<std::string> refusedClauseColumns;

        /** What a column name written in the clause expression being generated means. */
        ClauseColumnRule clauseColumnRule = ClauseColumnRule::columnOrDoubleQuotedString;

        /** Struct of the table a trigger is ON; OLD/NEW refs bind to it, not to the DML target table. */
        std::optional<std::string> triggerSubjectStructName;

        std::optional<std::string> activeWithCteStyle;
        std::map<std::string, std::string> withCteLegacyColVarByPipeKey;
        std::map<std::string, std::string> withCteCpp20MonikerVarByCteKey;
        std::map<std::string, std::string> withCteCpp20ColVarByPipeKey;
        std::map<std::string, std::string> withCteIndexedColVarByPipeKey;
        std::vector<std::string> pendingAnchorCteBindings;
        /**
         *  Set by the WITH generator before it generates the body of a CTE and taken by the first
         *  select entered, the driving SELECT of the CTE: sqlite_orm reads the columns of a CTE off
         *  that select alone (`get_cte_driving_subselect`). The DISTINCT check and the `>>=` column
         *  names belong to it alone; the star it cannot read the columns off is spelled out in every
         *  arm of the body (`cteBodyResultColumns`), so the arms keep one column count.
         */
        bool pendingCteDrivingSelect = false;
        /**
         *  Set by the WITH generator with the driving SELECT of a compound CTE body and taken by
         *  that select: the value type of each of its NULL columns the CTE reads back as the
         *  `std::optional` of, nullopt for the rest (`CteDrivingNullColumns::cppTypes`).
         */
        std::vector<std::optional<std::string>> pendingCteDrivingNullColumnCppTypes;
        /**
         *  Set by the WITH generator with the driving SELECT of a compound CTE body and taken by
         *  that select: the type each of its columns is widened to for the arms after it to read
         *  back whole, nullopt for the rest (`CteDrivingWidenedColumns::cppTypes`).
         */
        std::vector<std::optional<std::string>> pendingCteDrivingWidenedColumnCppTypes;
        /**
         *  Set by the WITH generator for the whole of a compound CTE body: the literals of its arms
         *  given in a form that keeps the affinity of the column of the CTE
         *  (`CteDrivingWidenedColumns::literalArms`).
         */
        CteBodyLiteralArms cteBodyLiteralArms;
        /**
         *  Set by the WITH generator before it generates the body of a CTE with no column list:
         *  the driving SELECT of that body, the one sqlite_orm takes the CTE's columns from, fills
         *  `anchorCteAliasColumnMembers` and clears it, so the arms after it leave the list alone.
         */
        bool collectingAnchorCteAliasColumnMembers = false;
        /**
         *  The member pointer `&T::x` of each result column of that driving SELECT that is a column
         *  of a table alias, empty for any other column. sqlite_orm reads `alias_column<…>(&T::x)`
         *  as an unnamed expression and gives the CTE column a numeric alias, so `column<cte_0>(&T::x)`
         *  finds no column ("Column not found") unless the CTE names the member itself.
         */
        std::vector<std::string> anchorCteAliasColumnMembers;
        /**
         *  The member pointer `&T::x` of each result column of that driving SELECT that is a column
         *  of a table or of a table alias, empty for any other column, and the normalized key of the
         *  CTE it is collected for. The driving SELECT files them under `cteColumnMemberByPipeKey`
         *  once its result list is generated, before a recursive arm reads the CTE.
         */
        std::vector<std::string> anchorCteColumnMembers;
        std::string anchorCteKey;
        /**
         *  Set by that driving SELECT when two of its result columns are read through one member,
         *  which then names neither of them apart (see `WithCodeGenerator::generateWithQuery`).
         */
        bool anchorCteRepeatsMember = false;
        /**
         *  `cte|column` (normalized) → the member pointer `&T::x` the driving SELECT of a CTE with no
         *  column list reads that column through. An `AS` name declares no member: sqlite_orm refers
         *  to the column of `WITH c AS (SELECT id AS cid FROM users)` as `column<cte_0>(&Users::id)`,
         *  and `&Users::cid` names a member `Users` does not have.
         */
        std::map<std::string, std::string> cteColumnMemberByPipeKey;
        /**
         *  `cte|column` (normalized) → the field a column of a CTE is read through, for the columns
         *  its driving SELECT reads off a NOT NULL column of the right side of a LEFT JOIN.
         *  sqlite_orm types `column<cte_0>(&U::y)` by the field `&U::y` is, so a row with no match
         *  comes back "" where SQLite answers NULL, and the driving SELECT cannot widen it:
         *  `as_optional(&U::y)` there names no column the CTE is then read through ("Column not
         *  found"). A select reading such a column resolves it to that field and takes it for one
         *  a LEFT JOIN null-extends, so it widens the column and every expression over it itself.
         */
        std::map<std::string, SourceTableColumn> nullExtendedCteColumns;
        /**
         *  `cte|column` (normalized) → the field a column of a CTE is read through, for every
         *  column its driving SELECT reads straight off a column of a source table, and for a
         *  column it computes the plain type the expression is generated as (card 738). A select that
         *  brings the CTE in by a LEFT JOIN reads a NULL in a row with no match whatever the field
         *  declares: `column<cte_0>(&U::x)` over a NOT NULL `x` read such a row back as 0 (card
         *  731), so that select resolves the column to this field and widens it.
         */
        std::map<std::string, SourceTableColumn> cteColumnFields;
        /**
         *  Keyed like `cteColumnFields`: the type a select reads a column of a CTE back through
         *  where its driving SELECT gives it as a column reference or a CAST narrower than an arm
         *  after it (`CteDrivingWidenedColumns::readBackCppTypes`, looked up by `cteColumnReadBackCppType`), and a CTE reading such a column
         *  straight off holds the same. sqlite_orm types `column<cte_0>(&T::id)` by the member, so
         *  `id AS v UNION ALL SELECT 2.5` read the 2.5 back as 2 (card 771).
         */
        std::map<std::string, std::string> cteColumnReadBackCppTypes;
        std::vector<Cpp20TableAliasDeclaration> cpp20TableAliasDeclarations;

        bool suppressWithCteStyleDecisionPoint = false;
        bool suppressTableAliasStyleDecisionPoint = false;
        /**
         *  Set while generating the outer SELECT of a WITH: a bare `SELECT *` must use the
         *  `select(asterisk<T>())` form (which nests into `storage.with(...)`), not `storage.get_all<T>()`
         *  (a storage method that cannot be a `with()` argument). Consumed once by the outer select.
         */
        bool withOuterSelect = false;
        /**
         *  Set while generating the operand of a logical NOT. `operator!` is the one sqlite_orm
         *  operator that keeps the `c(...)` wrapper its operand carries instead of unwrapping it,
         *  and the walker that collects the tables a statement reads stops at such a wrapper. A
         *  column reference generated here therefore takes the `column<T>(&T::x)` form, which
         *  names the same column and which that walker does read.
         */
        bool columnRefUnderLogicalNot = false;
        /**
         *  Set by the column reference branch when `columnRefUnderLogicalNot` made it emit that
         *  column-pointer form, and read back by the NOT that asked for it. A column naming a
         *  SELECT alias answers earlier, with `get<Alias>()`, and leaves this false: no column
         *  pointer came out of it, so it keeps the wrapper and the explanation that form replaces.
         */
        bool emittedColumnPointerUnderLogicalNot = false;
        /**
         *  Set by the column reference branch when the form it emitted names the table the column
         *  belongs to — `&T::x` or `column<T>(&T::x)`. A SELECT alias answers earlier with
         *  `get<Alias>()`, and a CTE column with a form naming the CTE, and both leave it false.
         *  `make_index` deduces the table an index is made for from its first argument, so an index
         *  that starts with anything else has to spell that table out.
         */
        bool emittedTableTypedColumnRef = false;
        /**
         *  The alias of the FROM source a reference that names no table binds to — the source
         *  `structName` was taken from — or nothing when that source carries no SQL alias. An
         *  aliased source is a recordset of its own to sqlite_orm: a column of it written as
         *  `&T::x` names the plain table instead, which sqlite_orm then adds to the FROM it infers
         *  (`FROM "Album", "Album" "a"`), and the select reads rows the SQL never asked for.
         */
        std::optional<TableAliasInfo> implicitSourceAlias;
        /**
         *  Set by the select generator while a select that will spell its FROM sources out with
         *  `from<...>()` is generated. Two of the forms that stand for a source lose its alias on
         *  the way into an inferred FROM — `cross_join<alias_b<T>>()` serializes as a plain
         *  `CROSS JOIN "t"`, and `count<alias_a<T>>()` names no table at all — so a form that has
         *  to name an alias asks first whether the FROM is going to be written out for it.
         */
        bool canNameInferredFromSources = false;
        /**
         *  Set by the select generator for the select being generated: the recordset types of the
         *  sources that reach sqlite_orm with no alias written for them — the leading source of a
         *  bare `*`, read as the plain struct through `get_all<T>()` or `asterisk<T>()`, and every
         *  source written as `natural_join<alias_b<T>>()`, which serializes as a plain
         *  `NATURAL JOIN "t"` wherever in the FROM it stands. A reference that would otherwise name
         *  one of them under its alias (the hidden FTS5 column a `docs MATCH …` stands for) has to
         *  name the plain table. `from<alias_a<T>>()` and a constrained `join<alias_a<T>>(on(…))`
         *  write the alias out — an aliased comma source is written as `join<alias_b<T>>(on(true))`
         *  for that reason.
         */
        std::vector<std::string> sourcesWrittenWithoutAlias;
        /**
         *  Set by the select generator for the select being generated: the aliases, as SQLite keys
         *  them, of its NATURAL joined sources a subquery reads past a FROM of its own that reads
         *  the table plain (`subqueryReadsAliasPastPlainTable`). `natural_join<alias_b<T>>()`
         *  would write such a source as that same plain table, so `naturalJoinTakesAlias` writes
         *  it with its alias.
         */
        std::vector<std::string> naturalJoinAliasesReadPastPlainTable;
        /**
         *  Set by the `count(*)` branch when it took `canNameInferredFromSources` up and named an
         *  aliased source, which leaves the inferred FROM with nothing standing for that source.
         *  The select generator reads it back: a `from<...>()` is what puts the source there.
         */
        bool countedAliasedSource = false;
        /**
         *  Set by the select generator for the select being generated: the CTE a `count(*)` counts
         *  over a FROM led by that CTE, where the table the branch would otherwise count is read
         *  through an alias alone (`countedLeadingCteSource`).
         */
        std::optional<std::string> countedLeadingCteTypedef;
        /**
         *  Set by the compound-select emitter when the form it handed back is a compound one —
         *  `union_(...)`, `union_all(...)`, `intersect(...)`, `except(...)`. A compound is a
         *  statement to sqlite_orm, not an expression: its serializer writes no parentheses of its
         *  own, so it only reads back as a subquery where the enclosing form supplies them. The
         *  scalar-subquery branch asks this back and leaves the statement unmapped otherwise.
         *  Nothing clears it after a read, and a CTE body is generated without clearing it either,
         *  so it can stay set past the form that set it: `selectLikeSubqueryForm()` resets it
         *  before the one read it makes, and a new reader has to do the same.
         */
        bool emittedCompoundSelectForm = false;
        /**
         *  The node whose whole generated code is a sqlite_orm subquery form — a `select(...)` or a
         *  compound one — set by the scalar-subquery branch as it hands that code back. A consumer
         *  whose slot has no form for a subquery compares the node it asked for against this one:
         *  the same subquery one level down, under a call or an operator, leaves a different node
         *  here and goes on standing where it stands. Nothing resets it: it is only ever compared
         *  against, never dereferenced, and `processMultiSql()` keeps every statement's AST alive to
         *  the end of the batch, so a stale value cannot equal a node of another statement.
         */
        const AstNode* emittedSubqueryFormNode = nullptr;
        /**
         *  The node whose whole generated code is a column of a table alias — `alias_column<A>(&T::x)`
         *  or `a->*&T::x` — and the member pointer `&T::x` that code reads, set as the code is handed
         *  back. Compared against like `emittedSubqueryFormNode`, and for the same reason never reset.
         */
        const AstNode* emittedAliasColumnNode = nullptr;
        std::string emittedAliasColumnMember;
        /**
         *  The node whose whole generated code is a column of a table or of a table alias, and the
         *  member pointer `&T::x` that code reads. Compared against like `emittedAliasColumnNode`.
         */
        const AstNode* emittedColumnNode = nullptr;
        std::string emittedColumnMember;
        /**
         *  The nodes generated as `rowid<T>()`, `oid<T>()` or `_rowid_<T>()` — a row id no member
         *  stands for. Unlike a member pointer or a column of an alias, that form is no operator
         *  argument of sqlite_orm and has no `operator!`, so an operator over one always wraps it in
         *  `c(…)`. Compared against like `emittedColumnNode`, and for the same reason never cleared.
         */
        std::set<const AstNode*> rowIdFunctionNodes;
        /**
         *  The node the enclosing form wraps in parentheses of its own, which is `where(...)` and
         *  nothing else: `where_t` serializes as `WHERE (…)`, while `having(...)`, `on(...)`,
         *  `order_by(...)` and every value slot write their argument bare. A compound subquery
         *  standing here is the one place it comes out as the SQL it was read from, so the
         *  scalar-subquery branch compares the node it was asked for against this one.
         */
        const AstNode* parenthesizedConditionNode = nullptr;
        /**
         *  The sqlite_orm recordsets the emitter has named while the select at hand was generated —
         *  `&T::x`, `alias_column<alias_a<T>>(&T::x)`, `asterisk<T>()`, `count<T>()` and the rest.
         *  A select that carries no `from<...>()` gets its FROM from sqlite_orm, built out of every
         *  recordset its arguments mention, and a subquery's tables are mentioned just as plainly as
         *  the outer ones: that is what turns a WHERE subquery into a cartesian product. The select
         *  generator compares this with its own FROM clause and writes the `from<...>()` out when
         *  they differ. Each select saves, clears and merges this back the way a subselect does with
         *  the alias maps, so a nested select decides for itself and its parent still answers for
         *  what it mentioned.
         */
        std::set<std::string> emittedTableTypes;
        /**
         *  Every recordset the code of the select at hand names itself, whether or not sqlite_orm
         *  can see it: a nested select merges its mentions into the set above, so that this FROM
         *  answers for the width sqlite_orm infers, but not into this one. The difference is what
         *  tells a mention this select has to spell out itself from one a subquery already answers
         *  for with a FROM of its own — a `from<...>()` fixes the level it stands on and no other.
         */
        std::set<std::string> ownEmittedTableTypes;
        /**
         *  The plain tables the select at hand names for the row id of an aliased source of its own
         *  that has no rowid alias — `rowid<T>()`, which sqlite_orm reads as a source of its own
         *  beside the alias. A FROM written out names them after its sources, the way the FROM
         *  sqlite_orm infers does, or the row id reads a table no FROM has.
         */
        std::set<std::string> ownRowIdPlainTableTypes;
        /**
         *  The set above minus the mentions sqlite_orm cannot see — the ones made under the field
         *  operand of a MATCH. Own and visible are two different things, and the halves of the
         *  criterion ask about different ones: whether the code has anything to hand sqlite_orm to
         *  infer a FROM from is a question about the mentions it can see, while the FROM written
         *  out still has to name every recordset this select names, visible or not.
         */
        std::set<std::string> ownVisibleEmittedTableTypes;
        /**
         *  How many queries are being generated one inside the other, the one at hand included:
         *  every select counts, and so does the statement an expression subquery is written in
         *  (`ExpressionSubqueryScope`), a DELETE, an UPDATE or a trigger step as much as a select.
         *  A select with no FROM that names a column of its own is a correlated subquery where a
         *  statement encloses it, and an unresolvable name where none does, so the two are told
         *  apart by whether this is above one.
         */
        size_t selectNestingLevel = 0;
        /**
         *  The tables the FROM of the select being generated names, as `ColumnNameScope::sourceTables`
         *  holds them; nothing outside a select, where the statement reads the table behind
         *  `structName`.
         */
        std::optional<std::vector<std::string>> selectSourceTables;
        /**
         *  The sources of `selectSourceTables`, one for each, as a column naming no table is
         *  written a member of them; nothing outside a select and until its FROM is read.
         */
        std::optional<std::vector<ColumnSource>> selectColumnSources;
        /**
         *  What a name was resolved against in every statement enclosing the expression subquery at
         *  hand, the innermost last. `ExpressionSubqueryScope` pushes the one it is written in.
         */
        std::vector<ColumnNameScope> enclosingColumnNameScopes;
        /**
         *  The result-column aliases of the expression subquery being generated, lowercased with
         *  their quotes stripped, each to the expression it stands for, once its result list is
         *  written: SQLite resolves a name its FROM does not declare in its ON, WHERE and ORDER BY
         *  against them before any enclosing query, but not in the result list itself. A subquery
         *  writes no `as<…>` for them, so such a name is generated as the expression it stands for,
         *  the one SQLite reads it as.
         */
        std::map<std::string, const AstNode*> selectResultColumnAliases;
        /**
         *  Set while the field operand of a MATCH is generated. `match_t` holds that operand, but
         *  sqlite_orm walks only the pattern argument of it (`ast_iterator<match_t<Field, X>>`
         *  iterates `node.argument` alone), so a recordset named there reaches the inferred FROM
         *  through nothing: `select(iif(match(&T::b, "x"), 1, 2))` serializes as
         *  `SELECT IIF("t"."b" MATCH 'x', 1, 2)` with no FROM at all and throws at run time. Such
         *  a mention is kept out of `emittedTableTypes` and of `ownVisibleEmittedTableTypes` for
         *  that reason, and kept in `ownEmittedTableTypes`, which the FROM written out for it still
         *  has to name.
         */
        bool emittingMatchField = false;

        /**
         *  Set while a column of an enclosing query's source is generated inside a subquery
         *  (`CorrelatedColumnScope`). The recordset that column names is no source of the subquery:
         *  `a.id` of `FROM users a` under `EXISTS (SELECT 1 FROM users u WHERE u.id = a.id + 1)` comes
         *  out as `&Users::id`, and weighed as the subquery's own mention it took the subquery's
         *  `from<alias_b<Users>>()` away, leaving sqlite_orm to read `"users"` as the inner row. So
         *  such a mention is recorded the way `recordCorrelatedTableType` records one.
         */
        bool generatingCorrelatedColumn = false;

        /**
         *  The `RowIdReadLog` levels of the queries the code at hand is written in, the innermost
         *  last (`QueryLevelScope`), and the level names are resolved in: the innermost one, but
         *  the enclosing query's while a correlated reference is generated (`CorrelatedColumnScope`).
         *  `statementQueryLevel` is the level of the UPDATE or the DELETE being generated, which a
         *  subquery reaches the row of through the statement's alias with no scope of its own.
         */
        std::vector<size_t> queryLevels;
        size_t queryLevel = 0;
        size_t statementQueryLevel = 0;
        RowIdReadLog rowIdReads;

        /**
         *  How many MATCH nodes have been generated so far. An operator compares the count before
         *  and after generating an operand to learn whether that operand holds a MATCH.
         */
        int generatedMatchCount = 0;

        /** Records a recordset the emitter has just named in the code of the select being generated. */
        void recordEmittedTableType(std::string typeName);

        /**
         *  Records a recordset named by a correlated reference to the row an enclosing statement is
         *  at — `u.id` of `DELETE FROM users AS u` inside a subquery. sqlite_orm still sees it and
         *  would widen an inferred FROM with it, so it goes into `emittedTableTypes`; but it is no
         *  source of the select at hand, which then writes its own `from<...>()` out.
         */
        void recordCorrelatedTableType(std::string typeName);

        /**
         *  Records a recordset the code of the select being generated names where sqlite_orm's
         *  `ast_iterator` does not look — the field operand of a MATCH, the `c(…)` an `operator!`
         *  keeps. It widens no inferred FROM and is no FROM to infer from, so it goes only into the
         *  set the FROM this select writes out has to name.
         */
        void recordHiddenTableType(std::string typeName);

        /** User-defined / extension functions used in the current statement (deduplicated by struct name). */
        std::vector<CustomFunctionUse> customFunctions;

        /** Records a custom function use if its struct name is not already present. */
        void registerCustomFunction(CustomFunctionUse use);

        /** Records a form whose sqlite_orm type has no default constructor, once per spelling. */
        void recordFormWithoutDefaultConstructor(std::string form);

        /**
         *  Records a comment explaining a generated form. A comment about something an AST node
         *  stands for is anchored at that node (`sourceSpanComment`) so a consumer underlines the
         *  SQL the hint explains; one about no single piece of the SQL is recorded plain.
         */
        void recordComment(CodegenComment comment);

        /** The count `commentsRecordedSince` measures from: how many comments stand recorded now. */
        size_t commentMark() const;

        /** Both journals' marks at once, for a generator that reports or drops what it recorded. */
        GenerationMarks mark() const;

        /**
         *  Copies out the distinct comments recorded past `commentMark()`, i.e. the ones whatever ran since
         *  recorded. This is how an entry point reports the comments of the node it was handed
         *  without taking the ones its statement had already recorded around it.
         */
        std::vector<CodegenComment> commentsRecordedSince(size_t mark) const;

        /**
         *  Moves out the distinct comments recorded past `mark`, leaving what was recorded before it
         *  in place. This is how a statement generated from a generator that was handed something
         *  else first carries off its own comments only: the earlier ones stay with whoever marked
         *  before them, so no mark taken further out ever names a stretch that has been emptied
         *  under it.
         */
        std::vector<CodegenComment> takeCommentsSince(size_t mark);

        /**
         *  Drops the comments recorded past `mark`, leaving the earlier ones in place. A generator
         *  that throws away what it generated — a fragment replaced by a placeholder, a statement
         *  that ends up with no code at all — marks before it starts and drops here: a comment
         *  explains the form some generated code took, and a consumer shown one for code it did not
         *  get reads it as a statement about the code it did.
         */
        void discardCommentsSince(size_t mark);

        /** Records the placeholder a funnelled `unsupportedPlaceholder…` is about to hand back. */
        void recordPlaceholder(PlaceholderSlot slot);

        /** The count the `placeheld…Since` readers measure from: how many stand recorded now. */
        size_t placeholderMark() const;

        /** Whether anything at all was placeheld past `mark`. */
        bool placeheldSince(size_t mark) const;

        /**
         *  Whether a placeholder standing in an expression slot was produced past `mark`, i.e.
         *  whether the code generated since then holds a comment where C++ expects an expression.
         */
        bool placeheldInExpressionSince(size_t mark) const;

        /**
         *  Whether a placeholder standing for a whole statement was produced past `mark`. Such a
         *  placeholder is a comment line of its own and compiles where a statement stands — and
         *  only there, so whoever is about to nest the code holding it inside something larger
         *  asks this first and gives the nesting up.
         */
        bool placeheldAsStatementSince(size_t mark) const;

        /**
         *  Drops what was placeheld past `mark`, leaving the earlier placeholders in place. A
         *  generator that throws away what it generated drops them along with the code that held
         *  them, exactly as it drops the comments recorded for it.
         */
        void discardPlaceholdersSince(size_t mark);

        /**
         *  How many statements of the current batch already declared each result variable
         *  (`rows`, `vtab`, …). `processMultiSql` carries it from one statement to the next so
         *  that every statement gets its own name.
         */
        std::map<std::string, int> batchVariableUses;
        /**
         *  Result variable names resolved for the statement being generated. Cached so that the
         *  main code and every regenerated alternative of one statement agree on the name.
         */
        std::map<std::string, std::string> statementVariableNames;

        /** `rows` for the first statement declaring it in the batch, then `rows2`, `rows3`, … */
        std::string statementVariableName(std::string_view baseName);

        /**
         *  Records that `code` was generated from `expression`, when the policy asks for the map of
         *  the generated code (`CodeGenPolicy::recordExpressionSpans`), and does nothing otherwise.
         *  The one funnel every expression span is recorded through, so with the policy off not a
         *  single one is.
         */
        void markExpression(SpannedCode& code, const AstNode& expression) const;

        bool useCpp20ColumnAliasStyle() const;
        bool useCpp20TableAliasStyle() const;
        /** Records a C++20 table alias to declare; the same alias over the same table is declared once. */
        void declareCpp20TableAlias(Cpp20TableAliasDeclaration declaration);
        bool withCteLegacyColalias() const;
        bool withCteCpp20Monikers() const;
        bool columnRefIsSelectAliasNoWrap(const ColumnRefNode& ref) const;
        bool isExplicitCteColumn(std::string_view cteKeyNorm, std::string_view columnName) const;
        /** Whether the CTE of `cteKeyNorm` is known to carry a column SQLite reads `columnName` as. */
        bool cteDeclaresColumn(std::string_view cteKeyNorm, std::string_view columnName) const;
        /**
         *  Whether the CTE of `cteKeyNorm` carries a column SQLite reads `columnName` as; nothing
         *  where the batch does not say every column of the CTE.
         */
        std::optional<bool> cteNamesColumn(std::string_view cteKeyNorm, std::string_view columnName) const;
        /**
         *  The member pointer `&T::x` sqlite_orm refers to the column `columnName` of the CTE of
         *  `cteKeyNorm` through: the member its driving SELECT reads that column through, or else the
         *  member of that name of the CTE's base struct. Empty when the CTE has neither.
         */
        std::string cteColumnMemberPointer(std::string_view cteKeyNorm, std::string_view columnName) const;
        /**
         *  The field a column `nullExtendedCteColumns` holds is read through, and `nullptr` for any
         *  other column — of the CTE keyed `cteKeyNorm`.
         */
        const SourceTableColumn* nullExtendedCteColumn(std::string_view cteKeyNorm, std::string_view columnName) const;
        /**
         *  The field `cteColumnFields` holds for the column `columnName` of the CTE keyed
         *  `cteKeyNorm`, or `nullptr`.
         */
        const SourceTableColumn* cteColumnField(std::string_view cteKeyNorm, std::string_view columnName) const;
        /**
         *  `nullExtendedCteColumn` for a reference node, resolved the way the emitter writes it
         *  `column<cte_0>(…)` in the select being generated.
         */
        const SourceTableColumn* nullExtendedCteColumn(const AstNode& node) const;
        /**
         *  `cteColumnField` for a reference node, resolved the same way: a column of a CTE read
         *  straight off a column of an earlier CTE reads through the field that one does.
         */
        const SourceTableColumn* cteColumnField(const AstNode& node) const;

        void registerSourceTable(std::string_view tableName, std::vector<SourceTableColumn> columns, bool hasRowid);

        /** Records that `tableName`, an identifier as a statement spelled it, is left out of the generated storage. */
        void markUngeneratableTable(std::string_view tableName);

        /** Records that `viewName`, a view an identifier of a statement names, is left out of the generated storage. */
        void markUngeneratableView(std::string_view viewName);

        /**
         *  Records that a table the database holds under `objectName` is left out of the generated
         *  storage. The name comes from `sqlite_master` and carries no quotes of its own, so it is
         *  keyed by `normalizeSchemaObjectName` — the identifier `"'sqlite_foo'"` a statement wrote
         *  and the name `'sqlite_foo'` the database stores are the same object and reach the same key.
         */
        void markUngeneratableSchemaTable(std::string_view objectName);

        /** Records that a view the database holds under `objectName` is left out of the generated storage. */
        void markUngeneratableSchemaView(std::string_view objectName);

        /** Whether `tableName` names a table of this batch that is left out of the generated storage. */
        bool isUngeneratableTable(std::string_view tableName) const;

        /**
         *  Whether a foreign key into `tableName` cannot be generated: the table is left out of the
         *  generated storage, or it is a virtual table, which no storage holds either.
         */
        bool isUngeneratableForeignKeyParent(std::string_view tableName) const;

        /**
         *  Whether the schema creates nothing by this name. Answers false whenever the whole
         *  schema is not known, so a statement generated by itself keeps every reference it makes.
         */
        bool isNameOutsideSchema(std::string_view name) const;

        /** `view` when every name the last statement referenced is a view, `table` otherwise. */
        std::string_view referencedUngeneratableKind() const;

        /** Struct name of a referenced table, recording the reference when the table is not generated. */
        std::string structNameForTable(std::string_view tableName);

        const SourceTableColumn* findSourceTableColumn(std::string_view tableName, std::string_view columnName) const;

        /** Whether the batch declared a table or a view of this name, so that its columns are known. */
        bool isSourceTableKnown(std::string_view tableName) const;

        /** Whether the batch declared a table of this name that has a row id a qualifier reaches. */
        bool sourceTableHasRowid(std::string_view tableName) const;

        /**
         *  Whether `columnName` of the known table `tableName` is its row id: a name SQLite answers
         *  the row id with — `rowid`, `oid`, `_rowid_` — that the table declares no column of. The
         *  struct has no member of it then, and the reference is written `rowid<T>()`.
         */
        bool columnIsImplicitRowId(std::string_view tableName, std::string_view columnName) const;

        /** The rowid alias of the known table `tableName` (`id INTEGER PRIMARY KEY`), if it has one. */
        const SourceTableColumn* sourceTableRowidAlias(std::string_view tableName) const;

        /**
         *  The column the row id `columnName` of the aliased source `alias` is written as, where
         *  `columnIsImplicitRowId` and the table has a rowid alias: sqlite_orm writes no row id of
         *  an alias, so `z.rowid` over `FROM u z` is `alias_column<alias_a<U>>(&U::id)` and reads
         *  back what `U::id` reads. Null where the table has no rowid alias, and the reference is
         *  `rowid<U>()` of the plain table.
         */
        const SourceTableColumn* aliasRowIdColumn(const TableAliasInfo& alias, std::string_view columnName) const;

        /**
         *  The terms of the PRIMARY KEY of a known source table, a column once per term naming it —
         *  the parent key a foreign key stands for when it names no column of its parent. Empty for
         *  a table with no key; nullopt when the table's columns are not known at all.
         */
        std::optional<std::vector<const SourceTableColumn*>> sourceTablePrimaryKey(std::string_view tableName) const;

        /**
         *  The member a column name written in a constraint of the table being generated refers to,
         *  or nothing where the table declares no column of that name: there is no member pointer to
         *  write, so the caller has to answer with a diagnostic instead of with the constraint.
         *  Outside a CREATE TABLE there is nothing to resolve against and the answer is the name.
         */
        std::optional<std::string> constraintColumnMember(std::string_view columnName) const;

        /**
         *  The same resolution for a column reference inside a clause expression of that table,
         *  which is generated by a walk that cannot fail: a name no member may be written from is
         *  recorded in `refusedClauseColumns` and answered with something anyway, so that the site
         *  that asked for the expression can leave the clause out. Outside a CREATE TABLE the name
         *  itself.
         */
        std::string clauseColumnMember(std::string_view columnName);

        /**
         *  The string a column name written in a clause expression stands for where SQLite reads it
         *  as a string and not as a column: a double-quoted name the table declares no column of,
         *  in a clause that resolves names against the table's columns at all. Nothing elsewhere.
         */
        std::optional<std::string> clauseColumnAsStringLiteral(std::string_view columnName) const;

        /**
         *  The same answer for a column naming no table anywhere a statement is generated: inside a
         *  CREATE TABLE it is `clauseColumnAsStringLiteral`, and elsewhere a double-quoted name is
         *  a string where nothing SQLite resolves it against declares it — no source of the FROM
         *  of the query at hand nor of any query enclosing it, and no result-column alias. A
         *  backquoted or bracketed name is a column in every case ("no such column: zz"), so the
         *  spelling decides and not the lookup alone. A source whose columns the batch does not
         *  say may declare the name, and leaves it a column.
         */
        std::optional<std::string> columnAsStringLiteral(std::string_view columnName) const;

        /** The names `clauseColumnMember` could write no member from, taken out and cleared. */
        std::vector<std::string> takeRefusedClauseColumns();

        /** Whether a table's own constraints are being generated, so that its columns resolve names. */
        bool constraintColumnsTableIsBeingGenerated() const;

        /** Whether a qualified column reference names the table whose constraints are being generated. */
        bool constraintColumnsAreOfTable(std::string_view tableName) const;

        /**
         *  The member a column of a table this batch declared is written as, named after that table's
         *  own declaration: `REFERENCES o(K)` over a table declaring `k` is the member `k`. A table
         *  this batch never declared answers nothing, and the name is left as it was written.
         */
        std::string sourceColumnMember(std::string_view tableName, std::string_view columnName) const;

        /**
         *  The same answer for a column written as a member of the struct `structName`, for a site
         *  that knows the struct a reference comes out a member of but not the SQL name behind it —
         *  an alias, a CTE built over a table, the source of a SELECT. SQLite matches the name
         *  against the declarations ignoring case and quotes, so `SELECT ID FROM t` over a column
         *  declared `"Id"` is the member `Id`. A struct no single table of the batch is read into,
         *  or a column its table does not declare, leaves the name as it was written.
         */
        std::string structColumnMember(std::string_view structName, std::string_view columnName) const;

        /** The schema column `columnName` names in the one table of the batch read into `structName`. */
        const SourceTableColumn* findStructColumn(std::string_view structName, std::string_view columnName) const;

        /**
         *  The schema column an expression is generated as a member of, or `nullptr` where the
         *  form the emitter writes names no column of a source table. The field the generated
         *  struct declares is the C++ type an argument written as `&T::a` is read back as, so
         *  this is what answers the type of such an argument — unlike `customFunctionArgType`,
         *  which falls back on a name heuristic and always answers something.
         *
         *  The form the emitter writes is what decides, not the name: a reference resolving to a
         *  CTE column, to a SELECT alias, to a view of the batch or to any other source answers
         *  `nullptr`, because none of those is read back through a field this schema declares and
         *  answering from a table that merely shares the name would type the reference from a
         *  column the generated code never names.
         */
        const SourceTableColumn* findReferencedColumn(const AstNode& node) const;

        /** What a column naming no table is resolved against in the query being generated. */
        ColumnNameScope columnNameScope() const;

        /**
         *  The source a column naming no table is written a member of: the one source of the
         *  select's FROM that declares the column, and the source `structName` was taken from where
         *  no single one does. SQLite refuses a name two of the sources declare ("ambiguous column
         *  name"), so over `FROM t JOIN u` a column of `u` alone is `u`'s, whichever comes first.
         */
        ColumnSource implicitColumnSource(std::string_view columnName) const;

        /** `implicitColumnSource` over the FROM of `scope` — an enclosing query, say. */
        ColumnSource implicitColumnSource(const ColumnNameScope& scope, std::string_view columnName) const;

        /**
         *  The table whose row id a column naming no table reads in the query being generated: where
         *  no source declares a column `rowid`, `oid` or `_rowid_`, SQLite answers the name with the
         *  row id of the one source that has a row id — `FROM w JOIN users` reads `users`'s when `w`
         *  is WITHOUT ROWID. `implicitColumnSource` answers that source. Nothing for any other name,
         *  and where no source is a known table with a row id.
         */
        std::optional<std::string> implicitRowIdTable(std::string_view columnName) const;

        /** The index in the FROM of `scope` of the source `implicitRowIdTable` answers the table of. */
        std::optional<size_t> implicitRowIdSourceIndex(const ColumnNameScope& scope, std::string_view columnName) const;

        /**
         *  Whether the aliased source `alias` reaches sqlite_orm with no alias written for it — one
         *  of `sourcesWrittenWithoutAlias`. Its columns are then the plain table's: the SQL has a
         *  `"users"` where the alias would stand, and an `alias_column<alias_a<Users>>` beside it
         *  names an `"a"` the statement does not have.
         */
        bool isWrittenWithoutAlias(const TableAliasInfo& alias) const;

        /**
         *  The alias a column qualified with `tableName` is written through — `alias_column<…>` or
         *  `a->*&T::x` — or null where the qualifier names no alias, or the alias of a source that
         *  `isWrittenWithoutAlias`: such a column is the plain table's, `&T::x`. A correlated column
         *  of an enclosing query (`qualifierEnclosingScope`) is answered in that query's aliases.
         */
        const TableAliasInfo* qualifierAlias(const QualifiedColumnRefNode& reference) const;

        /**
         *  The normalized name of the CTE a column qualified with `reference.tableName` is a column
         *  of, or nothing where the qualifier names no CTE. The qualifier names the source of the
         *  innermost query whose FROM writes that name — an alias, or a source's own name where it
         *  has none — so `x.nm` over `FROM c AS x` is `c`'s column, and `x.a` over `FROM users AS x`
         *  is no CTE's even when the WITH declares an `x`. A name no FROM writes is the CTE of that
         *  name, if there is one.
         */
        std::optional<std::string> qualifierCteTableKey(const QualifiedColumnRefNode& reference) const;
        /**
         *  The CTE key and the column name a reference node reads in the select being generated,
         *  the way the emitter writes it `column<cte_0>(…)`; `std::nullopt` for any other node.
         */
        std::optional<std::pair<std::string, std::string_view>> cteColumnReference(const AstNode& node) const;

        /**
         *  The CTE a qualifier names, the alias the source is read through where the FROM reads the
         *  CTE under several names, and whether a nearer FROM reads it as well.
         */
        struct QualifierCteSource {
            std::optional<std::string> cteTableKey;
            bool readByNearerFrom = false;
            std::optional<TableAliasInfo> alias;
        };

        /**
         *  What `qualifierCteTableKey` answers from. `readByNearerFrom` is whether the CTE is the
         *  plain source of an enclosing query that the FROM of the query at hand — or of one between
         *  the two — reads as well: `x.id` in `FROM c AS x WHERE EXISTS (SELECT 1 FROM c AS y WHERE
         *  y.id > x.id)`. Both are the one plain CTE then, and the nearer one answers for the column.
         */
        QualifierCteSource qualifierCteSource(const QualifiedColumnRefNode& reference) const;

        /**
         *  The source of the FROM at hand a `qualifier.*` reads when that source is a CTE, or nothing.
         *  A star's qualifier reaches no enclosing query: SQLite answers "no such table" there.
         */
        const ColumnSource* qualifiedStarCteSource(std::string_view qualifier) const;

        /**
         *  Whether the sources of one FROM that `reference.tableName` names leave the column to a
         *  query around it: they are all known and none of them has it — `u.nick` of `FROM users
         *  AS u WHERE EXISTS (SELECT 1 FROM orders AS U WHERE U.title = u.nick)` is the enclosing
         *  row's, since `orders` declares no `nick`. False where the FROM names no source so.
         */
        bool qualifiedSourcesLackColumn(const std::optional<std::vector<std::string>>& sourceTables,
                                        const std::optional<std::vector<ColumnSource>>& columnSources,
                                        const QualifiedColumnRefNode& reference) const;

        /** `qualifierAlias` among the aliases of one query, the one at hand or one around it. */
        const TableAliasInfo* qualifierAliasIn(const SqlNameMap<TableAliasInfo>& activeAliases,
                                               const std::vector<FromSourceAlias>& sourceAliases,
                                               const std::vector<std::string>& writtenWithoutAlias,
                                               const QualifiedColumnRefNode& reference) const;

        /**
         *  Of the aliased sources a qualifier names, the ones SQLite reads the column from: those
         *  declaring it, or else, for a name of the row id, those that have one.
         */
        std::vector<const TableAliasInfo*> sourcesAnsweringFor(const std::vector<const TableAliasInfo*>& sources,
                                                               std::string_view columnName) const;

        /**
         *  Registers the aliased `source` of the FROM at hand, read through `info`. The alias goes
         *  into `activeTableAliases` — and the table name too where `tableNameNamesAlias` — unless
         *  a source before it already took that name in some spelling: then the first one keeps
         *  it, and a column qualified with it is resolved by `qualifierAlias` among them all.
         *  Returns whether the alias is new to the FROM.
         */
        bool registerFromSourceAlias(const FromTableClause& source, TableAliasInfo info, bool tableNameNamesAlias);

        /** The alias the aliased `source` of the FROM at hand is read through, or null. */
        const TableAliasInfo* fromSourceAlias(const FromTableClause& source) const;

        /**
         *  Whether SQLite refuses `reference` as an ambiguous column: its qualifier names more than
         *  one source of the FROM at hand — `u.id` over `FROM users AS u, orders AS U` — and the
         *  column is not one that just one of them declares.
         */
        bool qualifierIsAmbiguous(const QualifiedColumnRefNode& reference) const;

        /**
         *  The struct a column qualified with `tableName` is a member of when the qualifier is the
         *  `statementTableAlias` and no source of the query at hand takes the name first; null
         *  otherwise.
         */
        const std::string* statementTableAliasStruct(std::string_view tableName) const;

        /**
         *  Whether the query at hand or a query around it, inside the UPDATE or DELETE, reads the
         *  table of `statementTableAlias` with no alias written. sqlite_orm writes a member of its
         *  struct `"users"."id"`, and there SQLite reads that name as the column of the subquery's
         *  own row rather than of the row the statement changes.
         */
        bool statementTableReadUnaliased() const;

        /**
         *  The enclosing query a column naming no table is a correlated reference to: the one
         *  SQLite resolves it in when the FROM of the query at hand declares no such column, and
         *  neither does any query between the two. An enclosing query reading a source whose
         *  columns the batch does not say — a CTE, say — is that query only where no other
         *  enclosing query declares the name, since SQLite takes the statement only where the name
         *  resolves somewhere. Nothing where the query at hand may declare the name, and where no
         *  single enclosing query is left.
         */
        const ColumnNameScope* correlatedColumnNameScope(std::string_view columnName) const;

        /**
         *  The enclosing query a column qualified with `reference.tableName` is a correlated
         *  reference to: the innermost one whose FROM names a source so, where the query at hand
         *  names none — `a.id` in `FROM users a WHERE EXISTS (SELECT 1 FROM posts p WHERE
         *  p.user_id = a.id)`. The column is written the way it is in that query, through its
         *  alias or as its plain table. Nothing where the query at hand names the qualifier, where
         *  no query around it does, and where the innermost one that does is an UPDATE or a DELETE.
         *  A table the query at hand reads under an alias only is no name of its own here: `users.a`
         *  in `FROM users x` is the enclosing query's where one names a source `users`, or else the
         *  row an UPDATE or a DELETE of `users` with no alias of its own changes — `DELETE FROM users
         *  WHERE EXISTS (SELECT 1 FROM users x WHERE x.a = users.a)`.
         */
        const ColumnNameScope* qualifierEnclosingScope(const QualifiedColumnRefNode& reference) const;

        /**
         *  The table, as the enclosing `scope` wrote it, where the source of that query that
         *  `reference` qualifies reaches
         *  sqlite_orm as its plain table — unaliased, or one of the `sourcesWrittenWithoutAlias`
         *  of that query — while a FROM nearer the reference reads the same table plain as well:
         *  `a.id` in `SELECT * FROM users a WHERE EXISTS (SELECT 1 FROM users WHERE users.id =
         *  a.id + 1)`. The generated `"users"."id"` is then the column of the nearer row. Nothing
         *  where the column reaches that query's row.
         */
        std::optional<std::string> qualifierTableShadowedByNearerFrom(const QualifiedColumnRefNode& reference,
                                                                      const ColumnNameScope& scope) const;

        /**
         *  The expression a result-column alias of the subquery at hand stands for where a column
         *  naming no table is that alias: its FROM declares no such column, and the name is used
         *  after the result list. Nothing where it is no such alias, and where the FROM may declare
         *  the name.
         */
        const AstNode* resultColumnAliasExpression(std::string_view columnName) const;

        /**
         *  Whether the FROM of `scope` declares a column `columnName`; nothing where one of its
         *  sources is a table the batch declares no columns of, a CTE the batch does not name every
         *  column of, or another source no table answers for.
         */
        std::optional<bool> scopeDeclaresColumn(const ColumnNameScope& scope, std::string_view columnName) const;

        /** Best-effort C++ type for a custom-function argument: schema type when known, else the name heuristic. */
        std::string customFunctionArgType(const AstNode& argument) const;

        void registerColumn(const std::string& cppName, const std::string& cppType);
        void registerPrefixColumn(const std::string& cppName, const std::string& cppType);
        std::string syntheticColumnCppType(std::string_view cppIdentifier) const;
        std::string inferTypeFromNode(const AstNode& node) const;
        /**
         *  The type a column standing as an operand of `binaryOperator` takes from `otherOperand`.
         *  An arithmetic or bit operator reads both of its operands as numbers, so there the column
         *  takes only a numeric type: a truth value or a text beside it says nothing of the column.
         */
        std::string inferTypeFromOperandBeside(BinaryOperator binaryOperator, const AstNode& otherOperand) const;
        /**
         *  The one type every node in `nodes` is read through: the widest of what each of them is
         *  read back as — the schema type of a column a node references, what `inferTypeFromNode`
         *  says about any other node, and nothing for a NULL. A CASE has no type of its own in
         *  SQLite — it answers with the value of whichever branch matched — so the `R` of the
         *  generated `case_<R>` has to hold every branch result and the ELSE, not just the first
         *  branch.
         */
        std::string inferWidestTypeFromNodes(const std::vector<const AstNode*>& nodes) const;
        std::string generatePrefix() const;

        /**
         *  Clears what one statement records for the next one. `spelledInfinity` is left alone:
         *  it answers a reader that runs once the whole schema is generated — see the field.
         */
        void resetForGeneration();
    };

}  // namespace sqlite2orm
