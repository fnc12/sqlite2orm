# SQLite Syntax Coverage

Tracking parser coverage of SQLite syntax for the sqlite2orm tool.
Source: https://www.sqlite.org/syntaxdiagrams.html

Statuses:
- `[ ]` — not implemented
- `[~]` — partially implemented
- `[x]` — fully implemented
- `[!]` — not supported in sqlite_orm (validator error)

---

## Lexical (whitespace & BOM)

- [x] Space, tab, newline; form feed (`\f`) and vertical tab (`\v`) via `isspace`
- [x] Carriage return (`\r`) and CRLF (`\r\n`) as line breaks (line/column tracking)
- [x] Optional `\n\r` pairing (consume stray `\r` after `\n`)
- [x] Line comments `--` and block comments `/* */`
- [x] UTF-8 BOM (`EF BB BF`) skipped once at start of input (typical for editor/GUI paste)

**Public API:** `processSql(std::string_view)` in `sqlite2orm/process.h` — same pipeline for SQL from GUI/TUI, tests, or DDL extracted from a database file.

**Database introspection (phase 21.2):** `sqlite2orm/schema_reader.h` — `SqliteSchemaReader` (read-only open) exposes `sqlite_master` plus `PRAGMA table_xinfo`, `foreign_key_list`, `index_list`, `index_info`.

**Statement map (SQL ↔ generated code):** every assembly of more than one statement reports which statement each stretch of its code came from — `CodeGenResult::spans` for `generateSqliteSchemaHeader`, `joinGeneratedCodeWithSpans` for the batch behind the playground. A `GeneratedCodeSpan` names the offset and length in the generated code, the index of the statement it was generated from and that statement's place in the SQL it was parsed from; offsets and lengths count characters on both sides, as `CodegenWarning` does. A statement is on the map once per fragment it generated — a CREATE TABLE twice, for its struct and for its `make_table(...)` argument — and a statement codegen threw away is on it by nothing at all. In the `functional` savepoint style a matched RELEASE is on it by the lines closing the lambda it ends. The list is statement level for good and its spans never overlap; the finer map, down to expressions, comes as a list of its own.

**Expression map (SQL ↔ generated code):** with `CodeGenPolicy::recordExpressionSpans` set, a result also reports which expression of the SQL each stretch of its code came from — `CodeGenResult::expressionSpans` for a single statement, offsets counted from the start of its code, and `JoinedGeneratedCode::expressionSpans` for a batch, moved to where each statement's code landed (inside a `functional` savepoint's lambda too) and named by the statement's index. The spans are `GeneratedCodeSpan`s whose SQL side is the text of the expression, and they nest the way the expressions do: `a + 1` holds `a` and `1`, listed outer first. Off by default, and the code generated is the same either way. The map reaches into the expressions of a `SELECT` (result columns, `JOIN … ON`, `WHERE`, `GROUP BY`, `HAVING`, `ORDER BY`, `LIMIT`/`OFFSET`), of an `UPDATE` (`SET` values and `WHERE`), of a `DELETE` (`WHERE`) and of an `INSERT … VALUES` (every value, its upsert `SET` and `WHERE`), and inside them into every operator, predicate, `CAST`, `CASE`, `COLLATE` and function call with its arguments and `FILTER`. Not yet mapped inside — a gap, never a span pointing elsewhere: the body of a subquery or `EXISTS` (the subquery as a whole is on the map), a compound `SELECT`, `WITH`, a window's `OVER`, every DDL clause (`CHECK`, `DEFAULT`, generated column, index, trigger, view), `PRAGMA` and the schema header.

**Schema pipeline (phases 21.3–21.7):** `schema_process.h` (`processSqliteSchema`), `schema_header.h` (`generateSqliteSchemaHeader`), `codegen_policy.h` + `processSql(..., const CodeGenPolicy*)`, `json_emit.h` (`sqliteSchemaResultToJson`, via **nlohmann/json** single header downloaded at CMake configure). CLI: `sqlite2orm --db path.db` (header), `--db path.db --json`; both render through `schema_report.h` (`reportSqliteSchema`), so a schema with a statement that did not generate prints its diagnostics on stderr and exits 1 in either mode. `--std <14|17|20|26>` sets `CodeGenPolicy::targetCppStandard` in every mode (without it the CLI passes no policy, so the default C++20 applies), refuses any other value with exit 2, and `--json` names it in a top-level `targetCppStandard` field. `--json` also reports a top-level `coverage: {generated, total}` — how many `sqlite_master` rows the merged header carries (rows SQLite owns, `sqlite_...` and FTS5 shadow tables, are not counted) — and `--strict` exits 1 whenever `generated < total`, which also catches a statement that generated on its own but was left out of the header (a virtual table, anything resting on a dropped name); without `--strict` the exit code is unchanged. That statement is left out of `make_storage()` with a warning rather than taking the header with it — SQLite only compiles a view or trigger body when the object is used, so it stores bodies sqlite2orm refuses — and the name it created joins the ungeneratable set so nothing resting on it is emitted with a dangling reference. Merged header uses `using namespace sqlite_orm` inside `make_sqlite_schema_storage`; `CREATE VIRTUAL TABLE` is warned and omitted from `make_storage`. Both this header and the batch merge behind the playground (`joinGeneratedCode`) write a storage's indexes and triggers before the tables and views they are made for, through one rule: sqlite_orm up to and including v1.9.1 syncs the database objects of a storage in reverse declaration order, so the other order makes `sync_schema()` throw `no such table` against that release, while revisions after it sort the objects by dependency and take either one.

---

## expr (https://www.sqlite.org/lang_expr.html)

### Literals
- [x] numeric-literal (integer) — leading zeros (and the separators between them) are dropped so the C++ literal stays decimal like SQLite (`010` → `10`, `0009` → `9`, `0_9` → `9`); `0x0FF` and reals keep their spelling
- [x] numeric-literal (integer) beyond int64 — SQLite reads it as a REAL, so the C++ literal gets a fractional part (`9223372036854775808` → `9223372036854775808.0`); a hex literal wraps around instead (`0xFFFFFFFFFFFFFFFF` → `static_cast<int64_t>(0xFFFFFFFFFFFFFFFF)`, i.e. -1); a negated `0x8000000000000000` leaves the int64 range and is `hex literal too big`, as in SQLite (validator error; a DDL clause SQLite stores without compiling reaches codegen instead, where the sign is kept out of the C++ constant that could not hold it and the clause carries a warning). The sign is folded into the literal before its range is read, the way SQLite's own `codeInteger()` folds it, so `-9223372036854775808` is an INTEGER while `9223372036854775808` is a REAL. In an `INSERT ... VALUES` over a table this batch declared such a literal also decides the form of the generated statement (see insert-stmt), because the object form would send it through a struct field that cannot hold it
- [x] hex literal past int64 (more than 16 significant digits) — refused as `hex literal too big` wherever the statement compiles the expression (SELECT / DML / `CREATE INDEX`), which is where SQLite raises it too (`codeInteger()`); the clauses SQLite only stores the text of keep it and warn instead, leaving that clause out: a column `DEFAULT`, a column or table `CHECK`, a view body, a trigger body, and a `STORED` generated column — the last one warns and drops the whole table, because a column that lost its `as(...)` would be an ordinary column instead of a generated one, and everything resting on that table — a foreign key into it, an index, a trigger or a view naming it, however indirectly (a subquery in any expression, a trigger `WHEN` clause, a CTE) — is left out with it, because sqlite_orm cannot reference a type it does not map — in the header `--db` generates and in the snippet a `.sql` file, stdin or `-e` generates alike, where a statement may even name a table declared after it; a view that is left out is a name without a type in the same way, whether it is dropped for a hex literal in its own body, for resting on such a table, or for a `SELECT` sqlite_orm cannot spell, so a trigger `INSTEAD OF` it and a view selecting from it go with it; on its own such a `CREATE TABLE` generates `/* CREATE TABLE g — not supported for sqlite_orm */`, as an ungeneratable `CREATE VIEW` does. A `VIRTUAL` generated column (the spelling `AS (...)` defaults to) is compiled at `CREATE TABLE` time and refused, so it stays an error. A `PRAGMA` value is read with `sqlite3GetInt32()`, which answers 0 for it, so `PRAGMA user_version = 0x10000000000000000` generates `user_version(0)` with a warning, and `PRAGMA integrity_check` is an error because SQLite falls back to reading the value as a table name
- [x] numeric-literal (real / float) — a literal past the range of a double is an Inf to SQLite and ill-formed in C++, so it is spelled `std::numeric_limits<double>::infinity()` (one below the range, the `0.0` it rounds to), and the generated header takes `<limits>` along. A query carries the value bound, so it reaches SQLite there as the number it is; the clauses sqlite_orm writes into the DDL it creates a schema object with — a column `DEFAULT` or `CHECK`, a generated column, a table `CHECK`, an index, a trigger, a view — are generated and warned about instead, because sqlite_orm's serializer writes an infinity as `inf`, which SQLite reads as a column name: `sync_schema()` throws over a table or an index, and creates a trigger or a view that refuses every use of it (upstream sqlite_orm owns the spelling; the warning goes when it writes one SQLite reads as a number)
- [x] numeric-literal `_` digit separators (SQLite 3.46+) — `1_000_000` → `1'000'000`, `0x1_ffff` → `0x1'ffff`; a misplaced separator (`100_`, `1__0`, `0x_1f`) is an unrecognized token, as in SQLite
- [x] string-literal
- [~] blob-literal — `x'0102'` → `std::vector<char>{'\x01', '\x02'}`, which a query binds, so every byte of it travels whole. Partial because a clause sqlite_orm writes into the schema as text carries no bind: `field_printer<std::vector<char>>` prints a blob as the bytes themselves and `quote_blob_literal` wraps that in `x'…'`, so `x'4142'` reaches SQLite as `x'AB'`, a blob literal of the single byte 0xAB that it accepts without a word, and `x'0102'` as `unrecognized token: "x'\x01\x02'"`, which refuses the whole statement — the same printer on the pinned revision and on the v1.9.1 release. Such a clause is therefore left out with a warning: a column `DEFAULT`, a column or table `CHECK`, an indexed column or the `WHERE` of a partial index (the whole index goes — an index without the expression it is made for is a different index), a `STORED` or `VIRTUAL` generated column (the whole table goes, a column that lost its `as(...)` being an ordinary column), a trigger and a view (both whole, everything they are made of being that same text). `x''` is the one that survives: the printer writes nothing for it and `x''` is the empty blob in SQLite too, so an empty blob literal is generated wherever it stands
- [x] NULL
- [x] TRUE
- [x] FALSE
- [x] CURRENT_TIME
- [x] CURRENT_DATE
- [x] CURRENT_TIMESTAMP

### References
- [x] column-name
- [x] table-name.column-name
- [x] schema-name.table-name.column-name

### Unary operators
- [~] `-` (unary minus — folded into the numeric literal it precedes, as SQLite's own parser does; over any other operand generated as the `0 - expr` subtraction SQLite computes identically, because sqlite_orm's own unary minus reads back as 0. Over a predicate (`IN` / `BETWEEN` / `LIKE` / `GLOB` / `MATCH` / `IS [NOT] NULL` / `NOT`) neither form works — the generated code does not compile: codegen warning)
- [~] `+` (unary plus — an identity SQLite applies to the value, so the operand is generated and the plus is dropped, including for what the surrounding generation asks of that operand: `NOT +a` is generated exactly as `NOT a` is. The sign of a minus above one is read through it the way SQLite's parser reads it — `-+1` is the constant `-1` and `-+0x8000000000000000` the same `hex literal too big` a single minus over that literal is — while a COLLATE in between stops the fold, as it does in SQLite. Partial because the plus also takes the column's affinity out of the comparison it stands in, which sqlite_orm has no form for: over `t(a TEXT)` holding '1', SQLite answers `a = 1` with 1 and `+a = 1` with 0, and the generated comparison is the former either way. That loss is reported for the six comparison operators (`=`, `<>`, `<`, `<=`, `>`, `>=`) over a column reference, qualified or not: codegen warning. The report is that narrow and no narrower — `BETWEEN`, `IN` and the base expression of a `CASE` read the affinity the same way (`+a BETWEEN 1 AND 2`, `+a IN (1, 2)` and `CASE +a WHEN 1` all answer 0 / 'n' where the plus-less form answers 1 / 'y') and are silent, those branches dropping every codegen warning today, which card 1867000382920590460 owns; and the declared affinity of the column is not read, so the report also fires where the plus costs nothing, over an INTEGER column or one with no declared type, which card 1867077683549045974 owns. `LIKE`, `GLOB` and `MATCH` are correctly outside it: they do not apply a column's affinity at all, and `+a LIKE 1` answers what `a LIKE 1` does)
- [x] `~` (bitwise NOT)
- [~] `NOT` — `operator!` is the one sqlite_orm operator that keeps the `c(...)` its operand carries instead of unwrapping it, and the walk that collects a statement's tables and binds its values stops at such a wrapper. A column under a NOT is therefore generated as `column<T>(&T::x)` — the same SQL, but a form the walk reads, where `not c(&T::x)` came out with no FROM clause and threw `SQL logic error`; a column that names a SELECT alias stays `c(get<Alias>())`, because the aliased result column names the table already — and a value as `(c(0) + value)`, because an unbound literal made `NOT 0` answer NULL and `0 + x` is the numeric coercion SQLite applies in a boolean context anyway. A NOT over a NOT (or over the `!predicate` spelling of a negated `BETWEEN` / `LIKE` / `GLOB` / `MATCH`) is generated as `not cast<int64_t>(…)`: sqlite_orm's `negated_condition_t` is neither negatable nor an operator argument, so a second NOT over it does not compile. A NOT over a concatenation takes a CAST as well, but to REAL rather than to INTEGER: a `conc_t` is neither negatable nor an operator argument either, and a concatenation answers TEXT or NULL, whose truth SQLite reads through its real value — `NOT ('0' || '.5')` is 0 where `NOT CAST('0' || '.5' AS INTEGER)` is 1, and `NOT CAST(… AS REAL)` answers what `NOT …` does for every text value. A NOT over an OR needs nothing, because an OR is generated as the `or_condition_t` sqlite_orm negates. Partial because a NOT over a scalar subquery (`NOT (SELECT 1)`) is still generated as `not (select(1))`, which does not compile: sqlite_orm's `select_t` is neither negatable nor an operator argument either. Prefix `NOT` is also weaker than every binary operator SQLite has bar `AND` and `OR`, so its operand runs down to the `=` level: `NOT a + 1` is `NOT (a + 1)` and `NOT a IN (1, 2)` is `NOT (a IN (1, 2))`

### Binary operators (arithmetic)
- [x] `+` (add)
- [x] `-` (subtract)
- [x] `*` (multiply)
- [x] `/` (divide)
- [x] `%` (modulo)

### Binary operators (bitwise)
- [x] `&` (bitwise AND)
- [x] `|` (bitwise OR)
- [x] `<<` (shift left)
- [x] `>>` (shift right)

### Binary operators (comparison)
- [x] `=`
- [x] `==`
- [x] `!=`
- [x] `<>`
- [x] `<`
- [x] `<=`
- [x] `>`
- [x] `>=`

### Binary operators (string / pattern)
- [~] `||` (concatenation) — generated as `conc(left, right)` when an operand is a sqlite_orm condition, as `left || right` otherwise. C++ spells `or` and the concatenation with the same token, and sqlite_orm's two `operator||` overloads pick between `or_condition_t` and `conc_t` by the operands: `(a = 1) || 'x'` spelled `c(&T::a) == 1 || "x"` came out as `(a = 1) OR 'x'`. A predicate operand is delimited with a `cast<int64_t>(…)` already — the grouping the serialized SQL needs — and a `cast_t` is not a condition, so it keeps the operator spelling. Partial because a `conc_t` is `binary_operator<L, R, conc_string>` and nothing else — not negatable, not an `arithmetic_t`, not an operator argument at all — so a concatenation that really is one is an operand nothing can be built on: `((a = 1) || 'x') = 1`, `((a = 1) || 'x') AND 1` and `(EXISTS(SELECT 1) || 'x') = 1` all stop at the compiler where the accidental `or_condition_t` they used to build compiled and answered the wrong value. A NOT over one is generated as `not cast<double>(…)` — the CAST makes it an operator argument and keeps the value, because SQLite reads the truth of the text a concatenation answers through its real value; the other slots are silent so far
- [x] `LIKE`
- [x] `LIKE ... ESCAPE`
- [x] `GLOB`
- [x] `NOT LIKE`
- [x] `NOT GLOB`
- [ ] `REGEXP` / `NOT REGEXP` — parsed; SQLite reads it as a call of the application-defined `regexp(pattern, operand)`, which sqlite_orm has no form for, so the statement holding it is not generated: codegen warning on the REGEXP expression

### Binary operators (logical)
- [x] `AND`
- [x] `OR` — generated as `or_(left, right)` when neither operand is a sqlite_orm condition, as `left or right` otherwise. `or` is the C++ token `||`, which sqlite_orm reads as its concatenation unless one of the operands is a condition: `SELECT 1 OR 0` spelled `c(1) or 0` ran as `SELECT 1 || 0` and answered '10'. An operand spelled as a call takes the rest of the chain with it, so one OR reads one way throughout. `MATCH` is not merely absent from the conditions: `match_t` derives from nothing at all, so it is not an operand `or_()` accepts either (`or_() arguments must be bindable values or sqlite_orm-recognized operands`), and the operator spelling has no `operator||` to pick for it. The call spelling quotes such an argument instead — `a MATCH 'x' OR b` is generated as `or_(c(match(&T::a, "x")), &T::b)`, which compiles and serializes to the `("t"."a" MATCH 'x' OR "t"."b")` that was written, `or_()` unwrapping the `quoted_expression_t` right back to the expression it holds. That quote belongs to the call spelling alone: `c(match(…)) || c(match(…))` picks the *concatenation* `operator||`, serializes to `("t"."a" MATCH 'x' || "t"."b" MATCH 'y')` and fails on the first step with `unable to use function MATCH in the requested context`, which is why an OR over two operands that are no conditions is offered as the call and nothing else. A MATCH beside a condition needs no quote at all — `a MATCH 'x' OR b = 1` is generated as `match(&T::a, "x") or c(&T::b) == 1` — the comparison being the recognized operand `operator||` asks for. A constant beside a MATCH is kept in the SQL rather than bound — `a MATCH 'x' OR 1` is generated as `or_(c(match(&T::a, "x")), c(internal::literal_holder<int>{1}))` — because SQLite runs such an OR only by folding the constant away, which it cannot do for the `?` sqlite_orm binds every other literal as: `body MATCH ? OR ?` fails on the first step with `unable to use function MATCH in the requested context` where the `body MATCH 'x' OR 1` that was written answers every row. It is kept for the constants SQLite folds, an integer an `int` holds and `TRUE` / `FALSE`, on either side and whatever the MATCH stands under in the other operand, and the OR is spelled as the call, the only spelling that keeps the `literal_holder`. That the wrap is needed at all is an upstream gap, reported at https://github.com/fnc12/sqlite_orm/issues/1543. The one operand that still does not compile under an OR is a negated `MATCH`, and it compiles nowhere else either — `operator!` rejects `match_t` (https://github.com/fnc12/sqlite_orm/issues/1501) — so that is a gap of the negation rather than of the OR

### IS operators
- [x] `IS NULL` — `IS` is a binary operator on the `=` level and `NULL` an ordinary right operand,
  so the operand keeps parsing: `a IS NULL - 1` is `a IS (NULL - 1)`, a binary IS, generated as
  `is(&T::a, c(nullptr) - 1)`. `is_null(a)` is generated for a right operand that is exactly `NULL`
- [x] `IS NOT NULL` — the same rule: `a IS NOT NULL - 1` is `a IS NOT (NULL - 1)`
- [x] `ISNULL` (single keyword)
- [x] `NOTNULL` (single keyword)
- [x] `NOT NULL` (two keywords)
- [x] `IS expr` — generated as `is(left, right)`, the only spelling sqlite_orm has: there is no C++ operator for it. The arguments go in as they are generated and never `c()`-quoted on their own, since sqlite_orm has no serializer for a bare `quoted_expression_t` (`is(&T::a, c(0))` does not compile, while an operator over a quoted leaf such as `c(0) - 1` unwraps the quote itself). `is_t` is a `binary_condition`: it counts as a condition for AND / OR, is parenthesized as an operand, and its result column is a `bool` that is never NULL, so no `as_optional()`. Like `=`, it does not compile as an operand of arithmetic or of `<` / `>` (no overload for a condition there). A TRUE or FALSE on the right — through parentheses and a COLLATE, not under a sign — makes every operator of the family a truth test of the left operand, as in SQLite (`2 IS TRUE` is 1 where `2 IS 1` is 0, `'x' IS FALSE` is 1): the left operand goes in as `and_(left, true)`, its truth as 1, 0 or NULL, so `a IS TRUE` is generated as `is(and_(&T::a, true), true)` and `a IS NOT FALSE` as `is_not(and_(&T::a, true), false)`. `a IS +TRUE` and `TRUE IS a` compare with 1 as SQLite does, and stay `is(&T::a, true)` / `is(true, &T::a)`
- [x] `IS NOT expr` — generated as `is_not(left, right)`, the same rules
- [x] `IS DISTINCT FROM expr` — generated as `is_distinct_from(left, right)`, which sqlite_orm declares only against SQLite 3.39.0+ headers (`SQLITE_VERSION_NUMBER >= 3039000`), the release that added the operator; a codegen comment names `is_not(left, right)` as the same comparison for older headers
- [x] `IS NOT DISTINCT FROM expr` — generated as `is_not_distinct_from(left, right)`, the same version rule; `is(left, right)` for older headers

### Special operators
- [~] `BETWEEN expr AND expr` — generated as `between(operand, low, high)`, and sqlite_orm declares it `between(A, T, T)`: both bounds have to reach C++ as one type. Integer bounds of two widths are given one by a `static_cast<int64_t>` on each of them (`x BETWEEN 1 AND 3000000000`, where C++ types the one constant `int` and the other `long`), which SQLite carries unchanged, TRUE and FALSE among them. Partial because bounds with nothing to widen to have no working form at all — an integer bound next to a real, a string, a blob, a NULL, a column or a nested expression — and the generated code does not compile: codegen warning. Silent where nothing here types both bounds: two columns, two expression nodes and a bind parameter the caller declares. Independent of the field the prefix infers for the column, which widens to the wider bound
- [~] `NOT BETWEEN expr AND expr` — the same bounds rule
- [~] `IN (expr-list)` — generated as `in(operand, {...})`, one braced-init-list, and sqlite_orm declares it `in(A, std::initializer_list<E>)`: every value has to reach C++ as one type, by the same rule the bounds of a BETWEEN are under. Integer values of two widths are given one by a `static_cast<int64_t>` on each of them (`x IN (1, 3000000000)`, `x IN (1, 2, 0xDEADBEEF)`), and an empty list, which has no value to deduce `E` from at all, is generated as `std::vector<int64_t>{}` — sqlite_orm serializes it to the `IN ()` SQLite reads as always false. A list of `bool` values takes the same cast although it is one type already: the list is collected into a `std::vector<E>`, and a `std::vector<bool>` is the one vector the walk over a statement's bound values cannot read, so `in(&User::a, {true})` builds on its own and fails the moment a statement holds it. A bind parameter beside the values stops neither widening — it is typed by the caller, and the `int64_t` he declares is what the cast on the values beside it meets (`a IN (TRUE, ?)`, `a IN (1, ?, 3000000000)`). Partial because values with nothing to widen to have no working form — an integer beside a real, a string, a blob, a NULL, a column or a nested expression — and the generated code does not compile: codegen warning, naming the pair of values that proves it. Silent where nothing here types the values: columns alone, expression nodes alone, and a bind parameter the caller declares, which is not cast with the constants beside it either. Independent of the field the prefix infers, which widens to the widest value
- [x] `IN (select-stmt)`
- [!] `IN table-name` (table-valued IN — not in sqlite_orm; validator error)
- [~] `NOT IN (expr-list)` — the same list rule
- [x] `NOT IN (select-stmt)` (via `InNode` + subquery)
- [x] `EXISTS (select-stmt)`
- [x] `NOT EXISTS (select-stmt)`

### CASE
- [x] `CASE WHEN cond THEN result ... ELSE ... END`
- [x] `CASE expr WHEN value THEN result ... ELSE ... END`
- [x] CASE without ELSE
- [~] result type — `case_<R>` reads every row of the column through the one `R`, while SQLite answers a CASE with the value of whichever branch matched, so `R` is the widest type over all the branch results and the ELSE (the operand of a simple CASE is compared against rather than answered with, so it is not one of them): `bool` widens to `int`, `int` to `int64_t` and to the `double` that holds every int32 exactly, and anything to `std::string`, which reads back every storage class. An `int64_t` branch beside a REAL one is the pair with no number over it — a `double` drops every integer past 2^53, an `int64_t` the fractional part of a REAL — so that pair widens to text as well: `CASE WHEN a > 0 THEN a * 1 ELSE 1.5 END` is generated as `case_<std::string>().when(c(&T::a) > 0, then(c(&T::a) * 1)).else_(1.5).end()`, which reads both back as SQLite prints them. A branch naming a column of a CREATE TABLE of the batch contributes the type of the field that column is read into — `CASE WHEN age > 1 THEN name ELSE NULL END` over a TEXT `name` is `case_<std::string>`, over an INTEGER one `case_<int64_t>`, over a REAL one `case_<double>` — a NULL branch contributes nothing but the `as_optional`, and a BLOB column or blob literal beside anything else is read through the `std::vector<char>` that keeps every byte of it, an `std::string` stopping at the first NUL. A column no CREATE TABLE of the batch names (a query generated on its own, a column of a CTE or a view) is still read through the default `int`. A concatenation and a JSON arrow answer with text, so a branch holding one widens `R` to `std::string` — `CASE WHEN a THEN a || 'x' ELSE 1 END` comes back as `7x`, as in SQLite. A branch whose type the operation knows rather than the literal under it — a CAST, a function call — is still read through the `int` the inference answers by default, so `CASE WHEN a THEN trim(a || 'x') ELSE 1 END` comes back as 7 where SQLite answers `7x`
- [x] a view column of a CASE — the field a `make_view` struct holds for the column is widened over the branches and the ELSE the same way, and holds an `std::optional` as soon as a branch spells a NULL out or the CASE has no ELSE to answer with; a BLOB branch beside a non-BLOB one is an `std::vector<char>`, since an `std::string` stops at the first NUL byte a blob holds — the same type the `case_<R>` of that column is generated with

### CAST
- [x] `CAST(expr AS type-name)`
- [x] Multi-word type names (`UNSIGNED BIG INT`)
- [x] Type with size spec (`VARCHAR(255)`, `DECIMAL(10, 2)`)
- [~] A CAST to a name SQLite gives NUMERIC affinity (`NUMERIC`, `DECIMAL(10, 2)`, `DATE`, `ANY`, any name it does not know) is generated as `cast<double>`, which writes `CAST(… AS REAL)`. NUMERIC keeps a whole number an INTEGER and REAL does not, so over a = 7 sqlite3 3.51 answers `CAST(a AS NUMERIC) / 2` with 3 and `CAST(a AS NUMERIC) || 'x'` with '7x' where the generated SQL answers 3.5 and '7.0x', and `CAST(9007199254740993 AS NUMERIC)` is rounded. Partial because sqlite_orm has no cast that writes NUMERIC — codegen warning, anchored at the CAST
- [~] A CAST to a name holding `BOOL` is generated as `cast<int64_t>`, not the `bool` a column declared BOOLEAN maps to: BOOLEAN is no affinity SQLite knows, so the CAST converts to the NUMERIC affinity the name falls through to and never down to 0 or 1 — sqlite3 3.51 answers `CAST(7 AS BOOLEAN)` with 7, which the `cast<bool>` it used to be read back as 1. `cast<int64_t>` writes the same `CAST(… AS INTEGER)` `cast<bool>` did, so the SQL inside an expression is unchanged (`CAST(a AS BOOLEAN) / 2` is 3 and `CAST(a AS BOOLEAN) || 'x'` is '7x' over a = 7, as in SQLite). Partial because a fractional operand is still truncated: SQLite answers `CAST(1.5 AS BOOLEAN)` with 1.5, the generated `CAST(1.5 AS INTEGER)` with 1, and sqlite_orm has no cast that writes NUMERIC — codegen warning, anchored at the CAST

### Subquery expression
- [~] `(select-stmt)` as scalar subquery — sqlite_orm parenthesizes a nested `select_t` (`COALESCE((SELECT "u"."b" FROM "u"), 1)`), so a plain subquery stands wherever an expression does. A COMPOUND one does not: `union_()` / `union_all()` / `intersect()` / `except()` build a statement, whose serializer writes no parentheses of its own, so the same subquery came out as `COALESCE(SELECT … UNION SELECT …, 1)`, `"t"."a" > SELECT …`, `EXISTS SELECT …` and `ORDER BY SELECT …` — SQL sqlite3 3.51 answers with `SQL logic error` — and as a result column beside a FROM it did not compile at all (`static_assert(… "Cannot use args with a compound operator")`). The two positions the enclosing form does bring the parentheses for are the whole condition of a `where(...)`, which serializes as `WHERE (…)`, and the right-hand side of `in(...)`; `having(...)`, `on(...)`, `order_by(...)` and every value slot write their argument bare. So a compound subquery is generated in those two and leaves the statement out with a codegen warning anywhere else, one level down from a WHERE included — `and_` writes its operands bare too. Partial for that reason. A plain subquery standing as the LEFT operand of a binary operator is quoted with `c()` the way a literal is: sqlite_orm declares its operators for an operator argument on at least one side and `select_t` is none, so `SELECT (SELECT b FROM u) + 1 FROM t` comes out as `c(select(&U::b)) + 1` — the same for `-`, `*`, `||`, `>`, `=` and `&` — and a subquery on the RIGHT, beside a wrapped left operand (`c(&T::a) > select(…)`), builds as it is. A plain subquery is otherwise no obstacle to a call that reads its result type off its arguments: `coalesce(select(&U::b), 1)` builds, with a NATURAL JOIN inside the subquery as well. What does not build there is a window function, subquery or no — `SELECT coalesce(sum(b) OVER (ORDER BY b), 1) FROM u` stops at `column_result_t<…over_t…>` having no `type` just the same — which is a gap of `over_t`, not of the subquery. A subquery with no FROM clause of its own that names a table has no sqlite_orm form at all: a `select(...)` with no `from<...>()` gets a FROM of every table its code names, so `SELECT (SELECT b) FROM t` ran as `SELECT (SELECT "t"."b" FROM "t") FROM "t"` and answered the first row of `t` for every row, where sqlite3 3.51 answers each row's own `b` — any expression over `b` the same, and a table named only by a subquery nested in it too. Such a select leaves the statement out with a codegen warning in every slot a subquery stands in, whichever statement holds it — a SELECT, a DELETE, an UPDATE, a trigger step, which takes the trigger with it (`UPDATE t SET b = (SELECT upper(b))` ran as `UPDATE "t" SET "b" = (SELECT UPPER("t"."b") FROM "t")` and wrote the first row's value into every row) — and so does a top-level SELECT with no FROM that names a table only through a subquery (`SELECT (SELECT count(*) FROM u)` read one row per row of `u`, and none over an empty one). A name that names no table and that the subquery's own FROM declares no column of is a correlated reference, which SQLite resolves in the nearest enclosing query whose FROM declares it: it is written the way that query writes it — `UPDATE t SET b = (SELECT x FROM u WHERE y = a)` is `select(&U::x, from<U>(), where(c(&U::y) == &T::a))`, where it used to name `&U::a`, a field `U` does not declare — the alias or the CTE of that query included. Where a FROM on the way reads a CTE, a derived table or a table the batch does not declare, the name stays the subquery's, since that source may declare it. A result-column alias of the subquery answers for such a name before any enclosing query, everywhere but in the result list itself, and is generated as the expression it stands for, the subquery writing no `as<…>` — `(SELECT uid AS Id FROM u WHERE Id > 150)` is `select(&U::uid, where(c(&U::uid) > 150))`. The ORDER BY, LIMIT and OFFSET of a subquery see no enclosing query in SQLite (`ORDER BY t.Id` there is "no such column"), so no name in them is correlated; an ORDER BY naming an alias whose expression reads the enclosing row has no spelling but the alias, and still names the subquery's struct

### Parenthesized expression
- [~] `(expr)` — grouping. The parentheses do not survive into the AST; the generated code spells the
  grouping out in C++ terms instead, because C++ ranks the emitted operators differently (SQL binds
  `||` tightest of the binary operators and C++ binds it loosest, and SQL gives `<<` `>>` `&` `|` one
  level below `+` and `-`) and because every one of them is left-associative there too, so a nested
  right operand would regroup even at equal precedence. An operand C++ would regroup is parenthesized,
  which is what tells `1 - (2 - 3)` from `1 - 2 - 3`; the functional spelling passes its operands as
  arguments and needs none. The C++ grouping is only half of it: sqlite_orm serializes the statement
  back into SQL, and there it parenthesizes an operand only when that operand is a binary operator or
  condition of its own, so a predicate (`IN`, `BETWEEN`, `LIKE`, `GLOB`, `MATCH`, `IS [NOT] NULL`,
  `NOT`) under an operator SQLite binds tighter is generated as `cast<int64_t>(predicate)` — the CAST
  delimits it in the serialized SQL and keeps what it stands for, which is `0`, `1` or `NULL` either
  way. The predicates take the same CAST the other way round: a predicate serializer parenthesizes
  none of its arguments, and SQLite binds `AND` and `OR` looser than every predicate, so an `AND` or
  an `OR` in the argument slot of `IN`, `BETWEEN`, `LIKE`, `GLOB`, `MATCH` or `IS [NOT] NULL` is
  generated as `cast<int64_t>(…)` as well — `is_null(or_(1, 0))` would come out `1 OR 0 IS NULL`,
  which SQLite reads as `1 OR (0 IS NULL)`, and `between(1, or_(1, 0), 3)` would come out
  `1 BETWEEN 1 OR 0 AND 3`, which SQLite does not parse at all. The values of an `IN` list are
  delimited by their commas and stay bare. Partial because a grouping that makes a comparison or a
  concatenation the operand of an arithmetic or a bitwise operator has no sqlite_orm form: that code
  does not compile; and because a predicate or a `NOT` standing in one of those same argument slots
  still comes out bare, which is the other half of the rank order (`a LIKE (b IS NULL)`,
  `(NOT a) IS NULL`) and is on master in the same shape

### Function call
- [x] `function-name(args)`
- [x] `function-name(DISTINCT arg)`
- [x] `function-name(*)`
- [x] `function-name()` — no args
- [~] `function-name(...) FILTER (WHERE expr)` → `.filter(where(...))` before `.over(...)` when present; sqlite_orm gives a `filter()` to `count(*)` and the aggregate function calls only, so a FILTER over anything else — a scalar function, a window function, MATCH in its function spelling, the argument-less `count()`, a user-defined function — has no form to generate the call as, and the call is placeheld with a warning underlining it rather than written out into code that does not compile. SQLite refuses the same thing at prepare (`FILTER clause may only be used with aggregate window functions` over a window function, `FILTER may not be used with non-aggregate upper()` over a scalar one) while storing a trigger or a view that holds it
- [~] `function-name() OVER window-name` → `.over(window_ref("..."))`; sqlite_orm gives an `over()` to the window functions, to `count(*)` and to the aggregate function calls — and to the `filtered_aggregate_function` a `filter()` over one returns, so an aggregate takes a FILTER and an OVER at once — so an OVER over anything else is refused the same way a FILTER is, rather than written out as the `.over(...)` no such form declares. SQLite refuses the same call at prepare (`upper() may not be used as a window function`) while storing a trigger or a view that holds it
- [~] `function-name() OVER (window-defn)` — PARTITION BY, ORDER BY, ROWS|RANGE|GROUPS frame, EXCLUDE; the same forms carry it, and the same refusal covers every other one

### Collation
- [x] `expr COLLATE collation-name` (parsed as CollateNode; codegen passes through + warning) — the dropped node leaves the operand under it exactly as it comes out bare: the `c(...)` wrap, the grouping, the `as_optional` a result column is widened with, the field a compared, BETWEEN'd, IN'd, LIKE'd, GLOB'd or MATCH'd column gets, and the name and type of an argument handed to a user-defined function. The one thing it does change is SQLite's own folding of a sign into a literal, which goes through parentheses but not through a COLLATE, so a minus over one keeps the `0 - x` subtraction form

### Trigger references
- [x] `NEW.column-name`
- [x] `OLD.column-name`

### RAISE
- [x] `RAISE(IGNORE)` / `RAISE(ABORT|FAIL|ROLLBACK, 'msg')` (trigger expressions; codegen `raise_*`)

### Bind parameters
- [!] `?` (parsed as BindParameterNode; validator error — use C++ variables)
- [!] `?NNN` (parsed as BindParameterNode; validator error)
- [!] `:name` (parsed as BindParameterNode; validator error)
- [!] `@name` (parsed as BindParameterNode; validator error)
- [!] `$name` (parsed as BindParameterNode; validator error)

---

## select-stmt (https://www.sqlite.org/lang_select.html)

### Core SELECT
- [x] SELECT result-columns → `storage.select(...)` / `storage.get_all<T>()`
- [x] SELECT DISTINCT → `distinct(...)`
- [x] SELECT ALL (parsed, no effect on codegen)
- [x] FROM table-or-subquery (single table)
- [x] FROM join-clause (INNER/LEFT/CROSS/NATURAL…, ON / USING)
- [x] WHERE expr → `where(condition)`
- [x] GROUP BY expr-list → `group_by(...)`
- [~] HAVING expr → `group_by(...).having(condition)`; parsed with no GROUP BY in front of it, the form SQLite also takes, but sqlite_orm has no spelling for that one (`group_by()` with no term is not SQL, and grouping by a constant is a different query over an empty table), so such a statement is not generated and warns instead
- [x] WINDOW name AS (window-defn) → trailing `window("name", ...)` args to `select(...)` (sqlite_orm)
- [x] ORDER BY ordering-term → `order_by(&T::col).asc()` / `.desc()`
- [x] LIMIT expr → `limit(n)`
- [x] LIMIT expr OFFSET expr → `limit(n, offset(m))`
- [x] LIMIT expr `,` expr → `limit(count, offset(off))` (SQLite's comma form puts the offset first)

### Result columns
- [x] `*` → `get_all<T>()`
- [x] `table.*` → `asterisk<Struct>()`
- [x] `schema.table.*` → parsed; codegen `asterisk<Struct>()` + warning (schema qualifier not represented in sqlite_orm mapping)
- [x] expr → `select(expr)` / `select(columns(...))`
- [x] expr AS alias (parsed, alias stored in AST)
- [x] expr whose value can be NULL → `select(as_optional(expr))`, so the row reads back as a `std::optional`. sqlite_orm types an operator expression from the operator alone — `double` for the arithmetic ones, `std::string` for `||`, `bool` for a comparison —, a BETWEEN, an IN, a LIKE and a GLOB (negated or not) `bool`, a CAST the type the CAST asks for, and a call of a built-in function the return type that function declares, and a NULL row would come back as 0 / "" / false. Widened only where SQLite can answer NULL: a literal cannot, nor can a predicate or a CAST over operands the SQL spells out, and `hex`, `quote`, `typeof`, `char`, `pi`, `randomblob`, `zeroblob`, `count`, `total`, `changes`, `random`, `last_insert_rowid`, `total_changes`, `json_quote`, `json_object`, `json_group_array` and `json_group_object` answer a value for a NULL argument at all. A call is ruled out only for the built-ins that answer NULL for no reason other than a NULL argument — `abs`, `coalesce`, `glob`, `ifnull`, `iif`, `instr`, `json`, `json_array`, `json_patch`, `json_valid`, `length`, `like`, `likelihood`, `likely`, `lower`, `ltrim`, `replace`, `round`, `rtrim`, `soundex`, `trim`, `unlikely` and `upper`, the list SQLite answered a value for over every non-NULL argument of a 11.7M expression corpus — `iif` for its three-argument form alone, the `iif(X, Y)` SQLite 3.48 added being `iif(X, Y, NULL)` and so NULL whenever X is false. Every other known function is widened whatever its arguments hold, because it answers NULL over arguments the SQL spells out — `nullif(1, 1)`, `date('bogus')`, `unicode('')`, `sign('abc')`, `substr(x'', 1)`, `printf('')`, `json_extract('{}', '$.a')`, `sqrt(-1)`, `ln(0)`, `sin('a')` — or, being an aggregate, over an empty rowset: `avg`, `group_concat`, `max`, `min` and `sum`. The corpus runs against libsqlite3 3.45.1, the version this project links, which unlike the `sqlite3` CLI in the image carries the math functions; the two directions do not cost the same, a widening for nothing being an `std::optional` that is always engaged and a missing one a silent 0. Left alone where sqlite_orm reports a nullable type already: a column carries its field's type, `abs`, `max`, `min` and `sum` are a `std::unique_ptr`, `coalesce`, `ifnull`, `nullif`, `iif`, `likely`, `unlikely` and `likelihood` carry the result of an argument — unless the call spells its own result type, which replaces what sqlite_orm deduces and holds no NULL, and then the widening is back on — NULL itself is a `std::nullptr_t`, a window function is either its argument's type or a rank SQLite always answers, and a user-defined function comes back as the type the generated `operator()` declares. A `/` or `%` counts whatever its operands are, because SQLite answers a division by zero with NULL. The SQL is unchanged — `as_optional` serializes to its argument — and a WHERE / ORDER BY / GROUP BY expression, which is not read back, is left alone
- [x] a bitwise result column → `select(cast<int64_t>(expr))`, so the whole int64 reaches the caller. sqlite_orm types `&`, `|`, `<<`, `>>` and `~` as `int`, which truncated every result past the int32 range: `SELECT a & -1` over `a = 9223372036854775807` read back as -1. SQLite answers a bitwise operator with an INTEGER or a NULL whatever its operands hold — checked over 1463 operand pairs against sqlite3 3.51, no REAL or TEXT among them — so the CAST keeps the value, `typeof` included, and only widens the C++ type. A random cross-check of 250 expressions against sqlite3 3.51 went from 18 wrong out of 172 to 1, the one left being the REAL `-9223372036854775808` generates. The CAST is a result column's alone: a WHERE / ORDER BY / GROUP BY expression is not read back and is left as it was, and only the top-level operator of a result column decides, so `(a & -1) + 1` is read back as the `+` is
- [ ] a `+`, `-`, `*`, `/` or `%` result column is read back through sqlite_orm's `double`, so an INTEGER result past 2^53 comes back rounded: `SELECT a + 0` over `a = 9223372036854775807` hands the caller 9223372036854775808. Nothing in sqlite_orm reads such a column as an int64 without a CAST, and a CAST to INTEGER cannot be added the way the bitwise one can: these operators answer a REAL as soon as an operand is one (checked over 1710 operand pairs against sqlite3 3.51) and the CAST would truncate it, and an overflowing `*` answers a REAL as well. So the column is generated as it was and carries a warning naming the operator, anchored at its token. The warning is left out where the SQL already bounds the result inside the range a double holds exactly. That bound is an upper bound on the magnitude of an INTEGER answer and is computed in the int64 domain SQLite computes in — carried in a `double` it would round itself down past 2^53 and go quiet on `9007199254740993 + 0`, the very first value that loses anything — and every step saturates rather than grows, an INTEGER SQLite cannot hold being a REAL the caller reads back exactly. A REAL or a NULL operand takes the whole expression out of the warning: `+`, `-`, `*`, `/` and `%` answer a REAL or a NULL whenever an operand is one, so there is no INTEGER left to lose and the `as_optional` already generated carries the NULL. Otherwise both operands have to be spelled out for `+`, `-` and `*`, except that a factor of zero bounds a `*` on its own; a dividend bounds `/`; and either operand bounds `%`. `~` is not one of them: it casts its operand to an INTEGER first, so `1 + ~9007199254740994.0` is reported. Closing it needs a type-only integer wrapper in sqlite_orm, the way `as_optional` is one for nullability

### Table or subquery
- [x] table-name
- [x] schema-name.table-name (FROM; codegen warning for schema)
- [x] table-name AS alias / table-name alias (alias map for `qual.col` codegen)
- [~] table-name INDEXED BY index-name / table-name NOT INDEXED — parsed after the alias, where SQLite reads it, and refused after a subquery or a table-valued function as SQLite refuses it. sqlite_orm has no form for either, so the statement is generated without the hint and warns: a hint picks the plan, never the rows, so the code answers what the SQL does, but SQLite may plan it otherwise, and for `INDEXED BY` the generated code also runs where SQLite refuses the statement (`no such index`, or `no query solution` for an index it cannot plan with). Partial for that reason
- [x] Comma-separated table-refs (parsed as implicit `CROSS JOIN`; codegen emits join chain). SQLite reads an ON or a USING after a comma the way it reads one after JOIN, and so does the parser: `FROM users, posts ON users.id = posts.user_id` answers the rows the constraint keeps. A constrained comma is generated as `join<T>(...)` with no warning: a comma raises no reordering barrier where the `CROSS JOIN` keyword does — measured on sqlite3 3.51.0 with EXPLAIN QUERY PLAN — so the generated join is an exact translation of it
- [!] (select-stmt) AS alias — subselect in FROM (not in sqlite_orm)
- [!] table-function-name(args) (parsed; validator error — not in sqlite_orm codegen)
- [x] (join-clause) — parenthesized join (parsed and flattened into plain join sequence)

### Join
- [x] JOIN ... ON expr
- [x] INNER JOIN
- [x] LEFT JOIN
- [x] LEFT OUTER JOIN
- [x] CROSS JOIN. One written with the keyword and carrying an ON or a USING is generated as `join<T>(...)` and warns: `cross_join_t` takes no constraint at all, and a CROSS JOIN answers the rows of an inner join — it differs from a JOIN only in that SQLite will not reorder the tables, which is what the warning is about
- [x] NATURAL JOIN
- [x] NATURAL LEFT JOIN
- [x] NATURAL LEFT OUTER JOIN
- [x] NATURAL INNER JOIN
- [x] NATURAL CROSS JOIN. Parsed as NATURAL JOIN and generated as `natural_join<T>()` with a warning: it answers the same rows, but the CROSS keeps SQLite from reordering the tables (measured on sqlite3 3.51.0 with EXPLAIN QUERY PLAN), and `natural_join_t` has no way to say that
- [x] JOIN ... USING(column-list)

### Ordering term
- [x] expr
- [x] ASC
- [x] DESC
- [x] COLLATE collation-name (SELECT ORDER BY — extracted from CollateNode)
- [!] NULLS FIRST (parsed into `OrderByTerm::nulls`; validator error — not in sqlite_orm)
- [!] NULLS LAST (parsed into `OrderByTerm::nulls`; validator error — not in sqlite_orm)

### Compound SELECT
- [~] UNION
- [~] UNION ALL
- [~] INTERSECT
- [~] EXCEPT

A result column of a compound SELECT is widened to `as_optional` the way a plain SELECT's is, and
widened in every branch at once: sqlite_orm reads a compound back through `std::common_type` of the
types its branches come out as, so `SELECT a + 1 FROM users UNION SELECT a * 2 FROM users` now reads
a NULL row back as an empty optional rather than as 0. The `cast<int64_t>` a plain SELECT puts on a
bitwise result column follows the same rule: when every branch of a column is a bitwise operator,
every branch is cast and they move from `int` to `int64_t` together, so
`SELECT a | 0 FROM users UNION SELECT a & -1 FROM users` over `a = 4294967296` reads back 4294967296
rather than 0.

What is still `[~]`: the widening needs one common type across the branches, so branches whose types
differ — `SELECT a & 1 FROM users UNION SELECT a + 1 FROM users`, where sqlite_orm types `&` as
`int` and `+` as `double` — are left as written and still read a NULL row back as 0. Widening one of
them alone is what has no common type at all (`std::optional<int>` beside an
`std::optional<double>`), and the generated code would stop compiling. A branch whose type only the
schema knows — a column reference, a call, a literal — is left alone for the same reason, unless
every branch spells the same expression over the same FROM clause: those are generated as the same
code and so come out as one type, and `SELECT length(a) FROM users UNION SELECT length(a) FROM
users` is widened the way a plain `SELECT length(a)` is. Calls that differ between the branches —
`length(a)` beside `length(b)`, or one read over another FROM — are still left as written, and so
is the CAST of a bitwise branch beside a branch of another type: `SELECT a | 0 FROM users UNION
SELECT 1` is still read back through `int`. A subquery in a branch changes
none of this — `SELECT a FROM t UNION SELECT (SELECT b FROM u LIMIT 1)` builds — and branches whose
types differ fail with or without one: `SELECT a FROM t UNION SELECT sum(b) FROM u` and the same
`sum(b)` inside a subquery both stop at `static_assert(… "Compound select statements must return a
common type")`, sqlite_orm reading the `sum` back as an `std::unique_ptr<double>` beside the
`std::optional<int64_t>` of `a`.

A compound SELECT standing as a scalar subquery is a separate matter: sqlite_orm has a form for it
only where the enclosing one supplies the parentheses its serializer omits — see the subquery
expression row above — and a raw insert has none for it at all
(`insert(into<U>(), columns(&U::b), union_(…))` trips `static_assert(… "Raw insert has invalid
arguments")`), so `INSERT INTO u(b) SELECT … UNION SELECT …` is placeheld whole.

### WITH (CTE)
- [~] WITH cte AS (select-stmt) — a subquery standing as a WHOLE column of a CTE has no sqlite_orm form: the columns of a CTE are read through `extract_colref_expressions()`, whose overload for a `select_t` is deleted, so `cte<cte_0>().as(select(select(&U::b)))` does not compile and the statement is left out with a codegen warning instead. That slot alone: the same subquery in the CTE's own WHERE, or under a CAST or a call inside the column, compiles and is generated. Under a binary operator inside the column it is generated as well, quoted with `c()` as the left operand of an operator is everywhere, see the subquery expression row. A select reading a CTE also spells its FROM out as `from<cte_0>()` wherever leaving it implicit would get it wrong, by the same rule an ordinary select is under: a subquery in the WHERE named its own table and sqlite_orm collected it into this FROM as a second source (`WITH recent AS (SELECT id, name FROM users) SELECT name FROM recent WHERE id IN (SELECT uid FROM orders)` answered the four rows of the product where SQLite answers two), and a select naming no recordset of its own left sqlite_orm nothing to infer a FROM from at all (`SELECT 1 FROM recent` answered one row where SQLite answers three). A CTE whose own SELECT has no `select(...)` form (a `GROUP BY`, a `HAVING` with no `GROUP BY` in it) leaves the whole statement as the placeholder `/* WITH: CTE SELECT not mapped to sqlite_orm */` with a codegen warning: without `storage.with()` nothing declares the CTE, and the outer statement used to read its name as a table — `storage.get_all<C>()` over a struct no schema declares, or a table of the same name the CTE shadows. A `WITH` inside the SELECT of an `INSERT`, a view or a trigger step is not mapped for the same reason, since `select(...)` embeds no CTE. The same reader has no overload for a `distinct_t` either, and the names collector leaves a column under DISTINCT unnamed, so a DISTINCT in the driving SELECT of a CTE is generated only over one result column with no alias and no CTE column list — a column is named by its member, `cte<cte_0>(&Users::name).as(select(distinct(&Users::name)))`, an expression keeps its numeric alias — and a `*`, several columns (`x.*` spelled out included), an alias or a column list leave the statement as that placeholder with a codegen warning: `distinct(columns(...))` there failed with `tuple index must be in range`. A DISTINCT in an arm after the driving one is generated as written
- [x] WITH RECURSIVE cte AS (select-stmt)
- [x] Multiple CTEs
- [x] CTE column names
- [x] AS MATERIALIZED / AS NOT MATERIALIZED → `.as<sqlite_orm::materialized()>()` / `.as<sqlite_orm::not_materialized()>()` in generated `with` (requires C++20 + `SQLITE_ORM_WITH_CPP20_ALIASES` in consuming project)
- [x] WITH … INSERT / REPLACE / UPDATE / DELETE → `storage.with(..., insert|replace|update_all|remove_all<...>(...))` when inner DML maps to sqlite_orm

### VALUES
- [x] VALUES(expr-list), (expr-list), ... (parsed as SelectNode; codegen generates `select(values(…))`)

---

## insert-stmt (https://www.sqlite.org/lang_insert.html)

- [x] INSERT INTO table (columns) VALUES (...)
- [x] INSERT INTO table VALUES (...) — the object form `storage.insert(T{...})`, except when a value cannot pass through the field it would reach in a table this batch declared, in which case the statement spells its column list out instead — `storage.insert(into<T>(), columns(&T::x), values(std::make_tuple(1)))` — which binds the value and leaves the affinity to SQLite, exactly as the SQL does. The object form sends every value through a struct field, and a field holds one storage class, while SQLite types a value by itself and applies the column affinity only afterwards, so the column list takes over for: a value of a storage class the field was not declared for (a number or a string into the `std::vector<char>` of a column with no type, a number or a blob into a `std::string`, a string or a blob into an `int64_t`, `double` or `bool`); `NULL` where the column is `NOT NULL`, so the field is not optional and `std::nullopt` does not initialize it; an expression (`1+1`), whose value only SQLite knows and which initializes no field at all; a decimal integer literal past the int64 range (`99999999999999999999`) or any REAL literal (`1.5`, `2.0`) reaching a field that holds whole numbers only (`int64_t` and `int`, and `bool` for a BOOLEAN column); a whole number no `double` holds exactly (`9223372036854775807`, `9007199254740993`) reaching a `double` field, which a braced initializer refuses outright; and any whole number besides 0 and 1 (`5`, `-1`, `1_0`, `0xFFFFFFFFFFFFFFFF`, `9223372036854775807`) reaching the `bool` field of a BOOLEAN column, whose NUMERIC affinity stores the number as SQLite typed it while the field turns it into 1 — or, over a `NOT NULL` column, does not compile at all. `TRUE` and `FALSE` are the 1 and 0 SQLite stores for them, so they keep the object form. A value the field does carry keeps the object form: a blob literal into a column with no type stays `T{std::vector<char>{'\x41'}}`, a string into a TEXT column stays `T{"a"}`, `NULL` into a nullable column stays `T{std::nullopt}` and `9007199254740992` into a REAL one stays `T{9007199254740992}`. A generated column is left out of that column list, as SQLite computes it, whichever of `AS (...)`, `... VIRTUAL`, `... STORED` and `GENERATED ALWAYS AS (...)` the DDL spells. Only the past-range literal carries a warning, naming the column and the form; the other switches are silent, because the bound statement stores exactly what SQLite stores (`1` into a column with no type is `integer|1`, `1.5` stays `real|1.5`, `2.0` becomes `integer|2`) and only the shape of the generated call changes. Left alone: a table this batch never declared (nothing is known about the field), `INSERT ... SELECT`, the explicit-column form above and a `DEFAULT` clause, which all bind the value already.
- [x] INSERT INTO table (columns) SELECT ...
- [x] INSERT INTO table DEFAULT VALUES
- [x] INSERT OR ABORT
- [x] INSERT OR FAIL
- [x] INSERT OR IGNORE
- [x] INSERT OR REPLACE
- [x] INSERT OR ROLLBACK
- [x] REPLACE INTO (alias for INSERT OR REPLACE)
- [!] RETURNING clause (parsed into `InsertNode::returning`; validator error — not in sqlite_orm)

### UPSERT
- [x] ON CONFLICT DO NOTHING
- [x] ON CONFLICT (columns) DO NOTHING
- [x] ON CONFLICT (columns) DO UPDATE SET ...
- [x] ON CONFLICT (columns) WHERE expr DO UPDATE SET ... WHERE expr (conflict-target `WHERE` parsed; codegen warns — not in sqlite_orm `on_conflict()`)

---

## update-stmt (https://www.sqlite.org/lang_update.html)

- [x] UPDATE table SET col=expr, ... WHERE ...
- [x] UPDATE OR ABORT (parsed; codegen omits OR + warning)
- [x] UPDATE OR FAIL (parsed; codegen omits OR + warning)
- [x] UPDATE OR IGNORE (parsed; codegen omits OR + warning)
- [x] UPDATE OR REPLACE (parsed; codegen omits OR + warning)
- [x] UPDATE OR ROLLBACK (parsed; codegen omits OR + warning)
- [~] UPDATE table INDEXED BY index-name / NOT INDEXED — generated without the hint, with the warning a SELECT gives; refused in a trigger body, as SQLite refuses it there
- [!] UPDATE ... FROM ... (SQLite 3.33+ — parsed; validator error; codegen warning)
- [!] RETURNING clause (parsed into `UpdateNode::returning`; validator error — not in sqlite_orm)

---

## delete-stmt (https://www.sqlite.org/lang_delete.html)

- [x] DELETE FROM table WHERE ...
- [x] DELETE FROM table (no WHERE)
- [~] DELETE FROM table INDEXED BY index-name / NOT INDEXED — generated without the hint, with the warning a SELECT gives; refused in a trigger body, as SQLite refuses it there
- [!] RETURNING clause (parsed into `DeleteNode::returning`; validator error — not in sqlite_orm)

---

## create-table-stmt (https://www.sqlite.org/lang_createtable.html)

### Table
- [x] CREATE TABLE name (column-defs)
- [x] CREATE TABLE IF NOT EXISTS
- [x] Schema prefix (main.table_name)
- [x] Table constraints in column list (PK, UNIQUE, CHECK, FK)
- [x] WITHOUT ROWID → `make_table(...).without_rowid()`
- [!] STRICT (parsed; codegen warning — not in sqlite_orm)

### Column definition
- [x] column-name type-name
- [x] column-name (no type)
- [x] Multi-word type names (UNSIGNED BIG INT)
- [x] Type with size spec (VARCHAR(255))
- [x] Type with precision (DECIMAL(10, 2))
- [~] A type name SQLite gives NUMERIC affinity (`NUMERIC`, `DECIMAL(10, 2)`, `DATE`, `DATETIME`, `STRING`, any name holding none of `INT`, `CHAR`, `CLOB`, `TEXT`, `BLOB`, `REAL`, `FLOA`, `DOUB`) → `double`. Partial because sqlite_orm declares a column by the `type_printer` of its member and none prints NUMERIC, so the table `sync_schema()` creates declares the column REAL, which keeps `1` as `real|1.0` where sqlite3 3.51 keeps `integer|1` — codegen warning, anchored at the type name. A table that already exists keeps its NUMERIC column, `sync_schema()` not comparing types, and the member reads either back as the same `double`. `BOOLEAN` maps to `bool`, declared INTEGER, whose affinity stores what NUMERIC does, and is not reported; neither is `ANY`, which has a report of its own
- [~] `ANY` → `std::vector<char>` in a STRICT table, where ANY is a datatype and not an affinity: the column takes a value of any storage class and stores it as it came, while the affinity rule has no case for the name and falls through to NUMERIC, so the column used to be mapped to a `double` member that read every text and blob in it back as 0 — silently, `sync_schema()` comparing a mapped column by name, notnull, default, pk and hidden and never by type. `std::vector<char>` is the one mapped type whose extractor reads every storage class rather than one of them. Partial because sqlite_orm has no type that carries a storage class: a stored INTEGER or REAL comes back as the bytes of the text SQLite renders it as, which for a REAL is 15 significant digits (`1.0/3` reads back as `0.333333333333333`), and a value written back through the member is stored as a BLOB whatever it was before — codegen warning, anchored at the type name. Outside a STRICT table `ANY` is a type name SQLite does not know, so the column has NUMERIC affinity and stays a `double`; the text that affinity could not convert is still stored as text and still reads back as 0, which the warning says instead. A CAST keeps the affinity rule either way, ANY being one there: sqlite3 3.51 answers `CAST('x' AS ANY)` with the integer 0, as it answers `CAST('x' AS NUMERIC)`

### Column constraints
- [x] PRIMARY KEY
- [x] PRIMARY KEY ASC → `primary_key().asc()`
- [x] PRIMARY KEY DESC → `primary_key().desc()` (and the column is no rowid alias, unlike ASC)
- [x] PRIMARY KEY conflict-clause → `primary_key().on_conflict_XXX()`
- [x] PRIMARY KEY AUTOINCREMENT
- [x] NOT NULL
- [x] NOT NULL conflict-clause (parsed and skipped — `not_null_t` has no conflict clause support in sqlite_orm)
- [x] CONSTRAINT name prefix (parsed and skipped)
- [x] UNIQUE → `unique()`
- [x] UNIQUE conflict-clause (parsed; `unique_t` has no conflict clause support in sqlite_orm)
- [x] CHECK(expr) → `check(expr)` (column-level, full expression support)
- [x] DEFAULT signed-number → `default_value(val)`
- [x] DEFAULT literal-value → `default_value(val)`
- [x] DEFAULT (expr) → `default_value(expr)` (supports functions like `date('now')`)
- [x] DEFAULT CURRENT_TIME
- [x] DEFAULT CURRENT_DATE
- [x] DEFAULT CURRENT_TIMESTAMP
- [x] COLLATE NOCASE → `collate_nocase()`
- [x] COLLATE BINARY → `collate_binary()`
- [x] COLLATE RTRIM → `collate_rtrim()`
- [x] COLLATE custom (parsed; generates warning for non-built-in collations)
- [x] REFERENCES table(column) → `foreign_key().references()` (table-level constraint in sqlite_orm)
- [x] REFERENCES table (without column)
- [x] GENERATED ALWAYS AS (expr) → `generated_always_as(expr)`
- [x] GENERATED ALWAYS AS (expr) STORED → `.stored()`
- [x] GENERATED ALWAYS AS (expr) VIRTUAL → `.virtual_()`
- [x] AS (expr) — shorthand for generated column → `as(expr)`

### Table constraints
- [x] PRIMARY KEY (columns) → `primary_key(&T::a, &T::b)`
- [x] UNIQUE (columns) → `unique(&T::a, &T::b)`
- [!] COLLATE / DESC on a key column (parsed; codegen warning — a table-level key of sqlite_orm
  takes bare member pointers, and `primary_key(...).desc()` writes the keyword before the list,
  which SQLite refuses)
- [x] A column a table-level PRIMARY KEY names more than once is named once in `primary_key(...)`,
  at the place it is first spelled at: that is the single place SQLite gives it in the key, and
  `PRAGMA table_info` — what `sync_schema()` compares a mapped table against — reports no second
  one. Where the collapse leaves a lone INTEGER column of a rowid table, it also turns the key into
  a rowid alias, which the multi-term key it came from is not; that is reported as a codegen
  warning, because sqlite_orm has no table-level key of two terms over one column to write instead,
  together with the member `insert()` leaves out (see the integral key below).
- [!] A repeat standing before a column the key has not named yet (`PRIMARY KEY(a, a, b)`) is a key
  no `primary_key(...)` is read back as: a rowid table ranks a key column by the term its name is
  first spelled at and leaves the rank the repeat sits at unused, so SQLite ranks `b` third while
  the generated key ranks it second and the key written as spelled ranks `a` second. Codegen
  warning — `sync_schema()` rebuilds such a table and the rows in it are lost. A WITHOUT ROWID
  table drops the repeat out of the key itself and leaves no gap, so it is carried over as stored.
- [!] A key the generated table writes over one column with an integral member (`int64_t` or
  `bool`) that is no rowid alias in the source table: sqlite_orm takes such a column for the rowid
  alias by the member's type alone and `insert()` leaves the member out, so in the database the
  header was generated from the row gets NULL (or the DEFAULT) instead of the value, or is refused
  where the column is NOT NULL, declared or implied by STRICT. `replace()` and
  `insert(into<T>(), columns(...), values(...))` write the value. When the column is declared with
  a type other than INTEGER (`INT`, `BIGINT`, `BOOLEAN`, `INTEGER(10)`, …) and has no column-level
  DESC, a database created from the generated code also makes it the rowid alias — SQLite aliases
  the rowid onto such a key only when the declared type is INTEGER exactly, and sqlite_orm declares
  every integral member INTEGER — so there `insert()` stores the next rowid, NOT NULL or not.
  Codegen warning, anchored at the type name, table-level or column-level, including a column-level
  DESC over INTEGER; an INTEGER key repeating its column (`PRIMARY KEY(a, a)`) is reported once, by
  the warning about the repeat, which carries the same `insert()` part. `sync_schema()` leaves the
  database the header was generated from alone either way.
- [x] CHECK(expr) → `check(expr)`
- [x] FOREIGN KEY (column) REFERENCES table(column) + ON DELETE/UPDATE actions
- [x] CONSTRAINT name prefix (parsed and skipped)

### Foreign key clause
- [x] REFERENCES table(columns) → `foreign_key().references()`
- [x] ON DELETE SET NULL → `.on_delete.set_null()`
- [x] ON DELETE SET DEFAULT → `.on_delete.set_default()`
- [x] ON DELETE CASCADE → `.on_delete.cascade()`
- [x] ON DELETE RESTRICT → `.on_delete.restrict_()`
- [x] ON DELETE NO ACTION → `.on_delete.no_action()`
- [x] ON UPDATE SET NULL → `.on_update.set_null()`
- [x] ON UPDATE SET DEFAULT → `.on_update.set_default()`
- [x] ON UPDATE CASCADE → `.on_update.cascade()`
- [x] ON UPDATE RESTRICT → `.on_update.restrict_()`
- [x] ON UPDATE NO ACTION → `.on_update.no_action()`
- [!] DEFERRABLE (parsed; codegen warning — not in sqlite_orm)
- [!] NOT DEFERRABLE (parsed; codegen warning — not in sqlite_orm)
- [!] INITIALLY DEFERRED (parsed; codegen warning)
- [!] INITIALLY IMMEDIATE (parsed; codegen warning)

### Conflict clause
- [x] ON CONFLICT ROLLBACK
- [x] ON CONFLICT ABORT
- [x] ON CONFLICT FAIL
- [x] ON CONFLICT IGNORE
- [x] ON CONFLICT REPLACE

---

## create-index-stmt (https://www.sqlite.org/lang_createindex.html)

- [x] CREATE INDEX name ON table(columns)
- [x] CREATE UNIQUE INDEX
- [x] CREATE INDEX IF NOT EXISTS
- [x] indexed-column: column-name
- [x] indexed-column: expr
- [~] indexed-column COLLATE collation-name — generated as `.collate("…")` over a column, and over an expression that takes a trailing COLLATE whole: a call, `CAST`, `CASE`, a literal, `~x`, a JSON arrow (generated as a `JSON_EXTRACT` call), an `IN` over a value list. Over an expression that ends in an operand of its own — every other binary operator, `NOT`, `BETWEEN`, `LIKE`, `GLOB`, `IS [NOT] NULL`, and the `0 - x` subtraction a negation is generated as — the collation is left out and codegen warns: sqlite_orm serializes an indexed column's collation as a bare COLLATE after the expression, with no parentheses around it, and SQLite binds COLLATE tighter than those operators, so `indexed_column(c(&T::b) || "x").collate("nocase")` stores `CREATE INDEX "i" ON "t" ("b" || 'x' COLLATE nocase)`, which SQLite reads as `"b" || ('x' COLLATE nocase)` and indexes a BINARY key where the schema it was generated from asks for a NOCASE one (`pragma_index_xinfo`, checked against sqlite3 3.51.0)
- [x] indexed-column ASC
- [x] indexed-column DESC
- [x] WHERE expr (partial index)
- [x] COLLATE / ASC|DESC in either order (SQLite-compatible loop)
- [x] an index whose first indexed column is an expression names the table it is made for — `make_index<T>(...)` — because `make_index` deduces that table from its first argument alone and only a column reference carries one
- [!] SQL without `IF NOT EXISTS` vs sqlite_orm always emitting `IF NOT EXISTS` in serialized DDL (codegen warns)
- [!] schema-qualified index or `ON` table (parsed; codegen warns)
- [!] a UNIQUE index whose first indexed column is an expression: `make_unique_index` takes that table as a template parameter defaulted behind its argument pack, which no explicit template argument list can reach, so the index has no form in sqlite_orm and is left out of the storage (codegen warns); its indexed columns and its partial `WHERE` are still generated, so everything they decide and warn about is reported. The missing overload is reported upstream: https://github.com/fnc12/sqlite_orm/issues/1543

---

## create-virtual-table-stmt (https://www.sqlite.org/lang_createvtab.html)

- [x] CREATE VIRTUAL TABLE name USING module
- [x] CREATE VIRTUAL TABLE IF NOT EXISTS
- [x] CREATE TEMP / TEMPORARY VIRTUAL TABLE (parsed; codegen warns)
- [x] schema-qualified virtual table name (parsed; codegen warns)
- [x] module-arguments: comma-separated expressions
- [x] FTS5 — column list → `struct` + `make_virtual_table` + `using_fts5(make_column(...), ...)`
- [x] FTS5 — non-trivial arguments (codegen stub + warn)
- [x] RTREE / RTREE_I32 — valid simple column lists → `using_rtree` / `using_rtree_i32`
- [x] RTREE — wrong arity or non-column args (validator and/or codegen)
- [x] generate_series — empty args → `make_virtual_table<generate_series>(..., internal::using_generate_series())`
- [x] dbstat — `using_dbstat()` / `using_dbstat("schema")` from literal
- [x] unknown module — comment stub + warn
- [!] SQL without `IF NOT EXISTS` vs sqlite_orm serialized DDL (codegen warns)

---

## create-trigger-stmt (https://www.sqlite.org/lang_createtrigger.html)

- [x] CREATE TRIGGER name
- [x] CREATE TRIGGER IF NOT EXISTS (parsed; codegen warns — not in `make_trigger()`)
- [x] BEFORE
- [x] AFTER
- [x] INSTEAD OF
- [x] INSERT
- [x] DELETE
- [x] UPDATE
- [x] UPDATE OF column-list
- [x] ON table-name
- [x] FOR EACH ROW
- [~] WHEN expr — `trigger_base_t::when()` keeps the expression in an `optional_container`, whose field is default-constructed before the expression is assigned to it, so only a WHEN clause whose every sqlite_orm type has a default constructor compiles. The comparisons, `AND` and `OR` produce a `binary_condition`, which declares one — an `OR` only because it is spelled `or_(...)`, since the `||` token it shares with a concatenation reads as the `binary_operator` behind `conc_t` — and a `CAST`, a `CASE`, a `COLLATE`, `MATCH` in either spelling, `CURRENT_*`, `RAISE()`, `count(*)` — including one wrapped in a `FILTER` or an `OVER`, since `count_asterisk_t::filter()` keeps only the expression of its `where` and `over_t` is an aggregate — the window functions (`row_number`, `rank`, `dense_rank`, `percent_rank`, `cume_dist`, `ntile`, `lag`, `lead`, `first_value`, `last_value`, `nth_value`), each of which generates an aggregate of its own rather than the `builtin_function_t` behind every other function call, and a subquery over a bare `FROM` (with `LIMIT`) hold only what they are given — those generate as before. The predicates (`NOT`, `IS [NOT] NULL`, `IN`, `BETWEEN`, `LIKE`, `GLOB`, `EXISTS` — but not `MATCH`, whose `match_t` is an aggregate), every arithmetic, bit and concatenation operator, the JSON arrows, every function call other than those, and a subquery carrying a `WHERE`, an `ORDER BY` — the one of a window definition included, the rest of which (`PARTITION BY`, the frame) is made of aggregates — a `DISTINCT` or a join constraint do not: SQLite stores such a trigger and the generated code does not compile (`use of deleted function optional_container<…>::optional_container()`), so it is generated with a codegen warning naming each form. A COMPOUND subquery is the one of them the statement is left out for instead: sqlite_orm has no expression form for a compound at all outside `where(...)` and `in(...)` — see the subquery expression row — so a WHEN over one carries the anchored warning of that row and generates nothing
- [x] BEGIN ... END
- [x] trigger-body: UPDATE statement
- [x] trigger-body: INSERT statement
- [x] trigger-body: DELETE statement
- [x] trigger-body: SELECT statement
- [x] RAISE(IGNORE) / RAISE(ROLLBACK|ABORT|FAIL, 'msg') in expressions
- [x] TEMP/TEMPORARY TRIGGER (parsed; codegen warns)
- [x] schema-qualified trigger or ON table (parsed; codegen warns)

---

## create-view-stmt (https://www.sqlite.org/lang_createview.html)

- [x] CREATE VIEW → annotated struct (`[[= "name"_orm_name]]`) + `make_view<T>(select(...))`;
  field types inferred from CREATE TABLE statements in the same batch / database (fallback:
  name heuristics + warning). Requires a C++26 compiler with reflection (P2996) — sqlite_orm
  auto-detects it (`SQLITE_ORM_REFLECTION_SUPPORTED` → `SQLITE_ORM_WITH_VIEW`); codegen
  attaches an explanatory comment.
- [x] Explicit view column list — `CREATE VIEW v(a, b) AS ...` names the struct fields
- [x] `SELECT *` / `t.*` in view body — expanded to the source table's columns
- [~] Views whose SELECT is not supported as a subexpression (e.g. GROUP BY) — warning,
  view omitted from `make_storage()`
- [~] schema-qualified view name (parsed; codegen warns, uses unqualified name)

---

## Window functions (https://www.sqlite.org/windowfunctions.html)

### Built-in window functions
- [x] row_number()
- [x] rank()
- [x] dense_rank()
- [x] percent_rank()
- [x] cume_dist()
- [x] ntile(N)
- [x] lag(expr, offset, default)
- [x] lead(expr, offset, default)
- [x] first_value(expr)
- [x] last_value(expr)
- [x] nth_value(expr, N)

### Window definition
- [x] PARTITION BY
- [x] ORDER BY (within window)
- [x] frame-spec (see below)

### Frame spec
- [x] ROWS BETWEEN ... AND ...
- [x] RANGE BETWEEN ... AND ...
- [x] GROUPS BETWEEN ... AND ...
- [x] UNBOUNDED PRECEDING
- [x] N PRECEDING
- [x] CURRENT ROW
- [x] N FOLLOWING
- [x] UNBOUNDED FOLLOWING
- [x] EXCLUDE CURRENT ROW
- [x] EXCLUDE GROUP
- [x] EXCLUDE TIES
- [x] EXCLUDE NO OTHERS (default; explicit form parsed and ignored)

### Named window
- [x] `OVER window-name` → `window_ref("...")`
- [x] `WINDOW name AS (...)` on SELECT → `window("name", ...)` in `storage.select(...)`

---

## Built-in functions (https://www.sqlite.org/lang_corefunc.html)

### Core scalar functions
- [x] abs(X)
- [x] changes()
- [x] char(X1,X2,...,XN) — generated as `char_(...)`, the name sqlite_orm declares it under, `char` being a type in C++
- [~] coalesce(X,Y,...) — sqlite_orm types the call as the common C++ type of its arguments (`common_argument_type<>`), and arguments with no common type — a text next to a number, a BLOB next to anything else, two `std::optional`s of different types, a NULL next to a number — took the `storage.select(...)` around the call down with them (`no type named 'type' in 'column_result_t<…>'`). Where the generated types say there is none, the call spells the type it is read back through instead. Where every argument that carries a value carries a NUMBER they all fit in, that type is the number they reduce to — a NULL carries no value of its own, SQLite answering such a call with one of the other arguments, and an `std::optional` is a wrapper around a value — so `coalesce(NULL, 1)` is `coalesce<int>(nullptr, 1)` and `coalesce(NULL, 1, 2.5)` is `coalesce<double>(…)`, an `int` being exact in a `double`, and nothing is lost to report. The numbers form a lattice and not a line: `int64_t` and `double` sit beside each other with nothing above them, a `double` losing every integer past 2^53 (9007199254740993 comes back as 9007199254740992) and an `int64_t` the fractional part of a REAL, so that pair falls through to the text fallback below rather than rounding silently — the same rule `CASE` reduces its branches by. Otherwise it is `std::vector<char>` when a BLOB takes part, which carries every byte of one, and `std::string` otherwise, which carries every storage class as its text; what that costs is reported at the column the value is read back into — a result column of a SELECT, a field of a view's struct — since a number comes back as its digits: codegen warning. A call standing in the column list of a scalar subquery spells its type but carries no report: the whole result-column report family stops at the outer column, `json_extract` included, on master as here; carded separately. The argument types are read in the scope of the SELECT the call belongs to, which for a call inside a scalar subquery or a view body is that select's own FROM clause and not the one the emitter stands in — a correlated name that FROM does not declare being read in the enclosing query, as it is generated; a select with no FROM clause of its own that names a column is not generated at all (see the scalar subquery row). Partial because only a constant and a column of a CREATE TABLE of the batch are answered for, and only where the generated code writes that column as a member of the table's struct; an argument sqlite_orm types out of what it is built over — a nested call, an operator, a CAST, a bind parameter, a column of a CTE or of a view, a column no schema names — is left as it is generated, so `coalesce(abs(a), 'x')` still does not compile
- [x] concat(X,...) (SQLite 3.44+)
- [x] concat_ws(SEP,X,...) (SQLite 3.44+)
- [x] format(FORMAT,...) (SQLite 3.38+)
- [x] glob(X,Y)
- [x] hex(X)
- [~] if(X,Y,Z) (SQLite 3.48+) — IIF under another name, generated as `if_(...)`, the name sqlite_orm declares it under, `if` being a statement in C++; typed and reduced the way `iif(X,Y,Z)` is, with the same partiality
- [~] ifnull(X,Y) — the arguments are reduced to one C++ type the way `coalesce(X,Y,...)` reduces them (`common_argument_type<0, 1>`), with the same spelled result type, the same report and the same partiality
- [~] iif(X,Y,Z) — the two branches are reduced to one C++ type the way `coalesce(X,Y,...)` reduces its arguments (`common_argument_type<1, 2>`, the condition taking no part), with the same spelled result type, the same report and the same partiality
- [x] instr(X,Y)
- [x] last_insert_rowid()
- [x] length(X)
- [x] like(X,Y)
- [x] like(X,Y,Z)
- [x] likelihood(X,P)
- [x] likely(X)
- [!] load_extension(X) — not in sqlite_orm
- [!] load_extension(X,Y) — not in sqlite_orm
- [x] lower(X)
- [x] ltrim(X)
- [x] ltrim(X,Y)
- [x] max(X,Y,...)
- [x] min(X,Y,...)
- [~] nullif(X,Y) — the arguments are reduced to one C++ type the way `coalesce(X,Y,...)` reduces them (`common_argument_type<0, 1>`), with the same spelled result type, the same report and the same partiality. The spelled type replaces the `std::optional` sqlite_orm wraps the deduced one in, so the result column is widened with `as_optional` instead — NULLIF answers NULL whenever its two arguments are equal
- [x] octet_length(X) (SQLite 3.43+)
- [x] printf(FORMAT,...)
- [x] quote(X)
- [x] random()
- [x] randomblob(N)
- [x] replace(X,Y,Z)
- [x] round(X)
- [x] round(X,Y)
- [x] rtrim(X)
- [x] rtrim(X,Y)
- [x] sign(X)
- [x] soundex(X)
- [x] sqlite_compileoption_get(N)
- [x] sqlite_compileoption_used(X)
- [!] sqlite_offset(X) — sqlite_orm declares it under SQLITE_ENABLE_OFFSET_SQL_FUNC, but on the pinned revision its factory checks its argument with a `polyfill::disjunction` the library does not define, so no call of it compiles; the call is not generated (codegen warning)
- [x] sqlite_source_id()
- [x] sqlite_version()
- [x] substr(X,Y)
- [x] substr(X,Y,Z)
- [x] substring(X,Y)
- [x] substring(X,Y,Z)
- [x] total_changes()
- [x] trim(X)
- [x] trim(X,Y)
- [x] typeof(X) — generated as `typeof_(...)`, the name sqlite_orm declares it under, `typeof` being a compiler extension in C++
- [x] unhex(X) (SQLite 3.41+)
- [x] unhex(X,Y) (SQLite 3.41+)
- [x] unicode(X)
- [x] unistr(X) (SQLite 3.50+)
- [x] unistr_quote(X) (SQLite 3.50+)
- [x] unlikely(X)
- [x] upper(X)
- [x] zeroblob(N)

### Aggregate functions
- [x] avg(X)
- [x] count(X)
- [x] count(*)
- [x] group_concat(X)
- [x] group_concat(X,Y)
- [x] max(X)
- [x] min(X)
- [x] sum(X)
- [x] total(X)
- [x] string_agg(X,Y) (SQLite 3.44+)

### Percentile functions (SQLITE_ENABLE_PERCENTILE)
- [x] median(X)
- [x] percentile(Y,P)
- [x] percentile_cont(Y,P)
- [x] percentile_disc(Y,P)

### Date/time functions
- [x] date(time-value, modifier, ...)
- [x] time(time-value, modifier, ...)
- [x] datetime(time-value, modifier, ...)
- [x] julianday(time-value, modifier, ...)
- [x] unixepoch(time-value, modifier, ...) (SQLite 3.38+)
- [x] strftime(format, time-value, modifier, ...)
- [x] timediff(time-value, time-value) (SQLite 3.43+)

### Math functions (SQLITE_ENABLE_MATH_FUNCTIONS)
- [x] acos(X)
- [x] acosh(X)
- [x] asin(X)
- [x] asinh(X)
- [x] atan(X)
- [x] atanh(X)
- [x] atan2(Y,X)
- [x] ceil(X) / ceiling(X)
- [x] cos(X)
- [x] cosh(X)
- [x] degrees(X)
- [x] exp(X)
- [x] floor(X)
- [x] ln(X)
- [x] log(X)
- [x] log(B,X)
- [x] log2(X)
- [x] log10(X)
- [x] mod(X,Y) — generated as `mod_f(...)`, the name sqlite_orm declares the MOD function under; the library's `mod()` is the `%` operator, which is a different function (`mod(7.5, 2)` is 1.5 and `7.5 % 2` is 1.0)
- [x] pi()
- [x] pow(X,Y) / power(X,Y)
- [x] radians(X)
- [x] sin(X)
- [x] sinh(X)
- [x] sqrt(X)
- [x] tan(X)
- [x] tanh(X)
- [x] trunc(X)

### JSON functions (SQLITE_ENABLE_JSON1 / built-in since 3.38)
- [x] json(json)
- [x] json_array(value1, ...)
- [x] json_array_length(json)
- [x] json_array_length(json, path)
- [x] json_array_insert(json, path, value, ...) (SQLite 3.53+)
- [x] json_error_position(json) (SQLite 3.42+)
- [x] json_extract(json, path, ...) → `json_extract<std::string>(…)`: sqlite_orm declares the call with a result type parameter that has no default, so a call generated without one does not compile. JSON_EXTRACT over one path answers the value at it, of whatever storage class the JSON holds, and `std::string` reads every one of them back as its text — reported on a result column; over two paths or more it answers the JSON array of what it found, which is text anyway. The missing default result type is reported upstream: https://github.com/fnc12/sqlite_orm/issues/1543
- [x] json_insert(json, path, value, ...)
- [x] json_object(label1, value1, ...)
- [x] json_patch(json1, json2)
- [x] json_pretty(json) (SQLite 3.46+)
- [x] json_pretty(json, indent) (SQLite 3.46+)
- [x] json_remove(json, path, ...)
- [x] json_replace(json, path, value, ...)
- [x] json_set(json, path, value, ...)
- [x] json_type(json)
- [x] json_type(json, path)
- [x] json_valid(json)
- [x] json_quote(value) → `json_quote<std::string>(…)`: the same result type parameter with no default, and text is what JSON_QUOTE always answers, reported upstream with `json_extract`: https://github.com/fnc12/sqlite_orm/issues/1543
- [x] json_group_array(value)
- [x] json_group_object(name, value)
- [x] json_each(json)
- [x] json_each(json, path)
- [x] json_tree(json)
- [x] json_tree(json, path)
- [x] `->` operator → `json_extract<std::string>(lhs, path)` (codegen warning: JSON_EXTRACT answers the SQL value at the path where `->` answers the JSON text of it — `'{"a":"s"}' -> '$.a'` is `"s"` in SQLite and `s` here; sqlite_orm has no form for the operator)
- [x] `->>` operator → `json_extract<std::string>(lhs, path)`, which SQLite answers value for value and storage class for storage class over the same path; the result type report a single-path JSON_EXTRACT carries on a result column is its, and not `->`'s: `->` answers the JSON text of the value, which is a text whatever the JSON holds, so reading it back through a `std::string` costs it nothing and only the divergence above is reported
- [x] both arrows take an abbreviated path the JSON_EXTRACT call they are generated as does not, so the path the operand spells out is expanded the way SQLite expands it: `'x'` → `$.x`, `'a.b'` → `$."a.b"`, `'[1]'` → `$[1]`, `1` → `$[1]`, `-1` → `$[#-1]`, and a `$` path as written. A path operand SQLite only expands while it runs — a column, a bind parameter, an expression, or a literal it reads as a REAL or a BLOB — is left as written and reported (codegen warning: the call takes the operand as written, and SQLite refuses a path that does not start with `$`)

---

## Constructs not supported by sqlite_orm

Legend: **`[!]`** — no sqlite_orm mapping (validator error, or warning where
noted). **`[x]`** — sqlite2orm emits sqlite_orm API for this construct. The
parser recognizes everything listed; this section tracks **downstream** support.

- [!] Subselect in FROM
- [!] NULLS FIRST / NULLS LAST
- [!] RETURNING clause
- [!] Unary minus over a predicate (`-(a BETWEEN 1 AND 9)`, `-(a IN (…))`, `-(a IS NULL)`, `- NOT a`, …) — sqlite_orm has no unary minus that reads back correctly, and the `0 - expr` spelling the other operands use would regroup a predicate SQLite binds looser than `-`; the generated negation does not compile (codegen warning)
- [!] A trigger `WHEN` clause over anything but a comparison, an `AND`/`OR`, a `CAST`, a `CASE`, a `COLLATE`, `MATCH`, `CURRENT_*`, `RAISE()`, `count(*)` (with a `FILTER` or an `OVER` that has no `ORDER BY`) or a window function (with an `OVER` that has no `ORDER BY`; a `FILTER` over one has no sqlite_orm form at all) or a subquery over a bare `FROM` — sqlite_orm holds the WHEN expression in an `optional_container`, which default-constructs it, and none of the predicate, operator or function types it would hold has a default constructor; the generated trigger does not compile (codegen warning naming each form, see create-trigger-stmt)
- [x] DROP TABLE — `storage.drop_table("name")` / `storage.drop_table_if_exists("name")`
- [x] DROP INDEX — `storage.drop_index("name")` / `storage.drop_index_if_exists("name")`
- [x] DROP TRIGGER — `storage.drop_trigger("name")` / `storage.drop_trigger_if_exists("name")`
- [x] VACUUM — `storage.vacuum()`
- [!] ALTER TABLE ADD COLUMN (runtime — `sync_schema()` in sqlite_orm)
- [!] ALTER TABLE RENAME (parsed; validator warns about `sync_schema()`)
- [!] ATTACH DATABASE (parsed as `AttachDatabaseNode`; validator error)
- [!] DETACH DATABASE (parsed as `DetachDatabaseNode`; validator error)
- [!] ANALYZE (parsed as `AnalyzeNode`; validator error)
- [!] REINDEX (parsed as `ReindexNode`; validator error)
- [!] EXPLAIN (parsed as `ExplainNode`; validator error)
- [!] EXPLAIN QUERY PLAN (parsed as `ExplainNode`; validator error)
- [x] PRAGMA — parsed as `PragmaNode`; supported names map to `storage.pragma` in sqlite_orm (`journal_mode`, `locking_mode`, `user_version`, `synchronous`, `application_id`, `busy_timeout`, `auto_vacuum`, `max_page_count`, `recursive_triggers`, `module_list`, `quick_check`, `integrity_check`, `table_info`, `table_xinfo`); schema-qualified `PRAGMA main.xxx` is a validator error; other pragma names are validator errors. The value is a name to SQLite (`nmnum`), not an expression, so every keyword its parser falls back to an identifier stands as one, `ON`, `DELETE` and `DEFAULT` included — `PRAGMA journal_mode = DELETE`, `PRAGMA locking_mode = EXCLUSIVE` and `PRAGMA recursive_triggers = no` are statements, while the 55 reserved words are a syntax error there. Each PRAGMA reads that text with a reader of its own, so a name reaches the generated call as the number its reader answers: `getSafetyLevel()` reads `full` as 2 and `extra` as 3 for `synchronous`, `getAutoVacuum()` reads `none`/`full`/`incremental` as 0/1/2, and `sqlite3DecOrHexToI64()` refuses a name for `max_page_count`, which leaves the limit alone and only reports it — `PRAGMA synchronous = full` generates `synchronous(2)` with a warning, not the `&User::full` a name handed to expression codegen used to become. sqlite_orm declares each of those setters as taking an `int`, so a limit past that range — `max_page_count` clamps at 0xfffffffe — generates no call at all, the warning naming the limit SQLite sets and saying that `max_page_count(int)` cannot pass it on. sqlite_orm hands a table name to `integrity_check` unquoted — `pragma_t::integrity_check(T)` streams the argument into the pragma text raw where `table_info` and `table_xinfo` run it through `streaming_identifier` — so a plain `storage.pragma.integrity_check("my table")` would prepare as `PRAGMA integrity_check(my table)`, a syntax error, and throw on a database that holds the table. The generated call therefore passes the name already quoted as an SQL identifier, inner double quotes doubled: `PRAGMA integrity_check('my table')` and `PRAGMA integrity_check("my table")` both generate `storage.pragma.integrity_check("\"my table\"")`, which SQLite unquotes back to the name it checks, so a name with a space or a reserved word such as `select` answers `ok` the way sqlite3 does; reported upstream: https://github.com/fnc12/sqlite_orm/issues/1543
- [!] SAVEPOINT (parsed as `SavepointNode`; validator error)
- [!] RELEASE (parsed as `ReleaseNode`; validator error)
- [!] highlight(), snippet(), bm25() — FTS5 auxiliary functions: sqlite_orm declares them over the FTS5 table's hidden column, which codegen does not write, so the call is not generated (codegen warning)
- [!] load_extension() — not in sqlite_orm
- [!] sqlite_offset() — declared in sqlite_orm, but its factory does not compile on the pinned revision; not generated (codegen warning)
