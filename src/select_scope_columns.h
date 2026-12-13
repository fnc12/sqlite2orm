#pragma once

#include <sqlite2orm/ast.h>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "codegen_context.h"
#include "codegen_utils.h"

namespace sqlite2orm {

    /**
     *  The sources one SELECT names in its own FROM clause, and the schema columns behind them.
     *
     *  What C++ type an argument of a call is read back as is answered from the struct the emitter
     *  writes that argument as a member of, which the context holds — while the emitter stands in
     *  the select the argument belongs to. Two askers do not: the inferrer of a view's fields,
     *  which runs after the view body was generated as a subquery that restored the scope it
     *  found, and the result column of a SELECT deciding about a scalar subquery nested in it,
     *  which stands in the OUTER scope. Both used to ask the context anyway and be answered over
     *  the wrong FROM clause — a name of the inner select resolving to a same-named column of an
     *  outer table, and the call typed from a column that is not in it. The lattice reducing the
     *  argument types to one stays where it is; resolving the NAME is what each scope does for
     *  itself, and that resolution is written here, once.
     *
     *  A select with no FROM clause of its own names no scope at all: every reference in it is
     *  correlated and read over the scope around it, which is what the emitter does too. Such a
     *  select is not given a scope of this class — the caller keeps the one it stands in.
     */
    class SelectScopeColumns {
      public:
        /**
         *  `enclosingResolver`, where given, answers for the query this select is a subquery of: a
         *  name this FROM declares no column of, and a qualifier naming no source of it, is a
         *  correlated reference SQLite resolves there, and the emitter writes it a member of that
         *  query's source. `enclosingNullExtension` answers `readsNullExtendedRow` for such a
         *  reference the same way.
         */
        SelectScopeColumns(const SelectNode& selectNode,
                           const CodeGeneratorContext& context,
                           ReferencedColumnResolver enclosingResolver = {},
                           NullExtendedReference enclosingNullExtension = {});

        /**
         *  The schema column `columnName` names under `tableOrAlias`, and `nullptr` where the
         *  qualifier names a source no CREATE TABLE of the batch answers for — a CTE, a view, a
         *  derived table, a name this scope does not hold at all.
         */
        const SourceTableColumn* findQualified(std::string_view tableOrAlias, std::string_view columnName) const;

        /**
         *  The schema column `columnName` names in the first source of this scope declaring one.
         *  This answers which column the SQL means; `resolve` answers which field the generated
         *  code reads it back through — see there.
         */
        const SourceTableColumn* findUnqualified(std::string_view columnName) const;

        /**
         *  The schema column a reference node is read back through in this scope, and `nullptr`
         *  for a node that is no reference or names no column of a source table.
         *
         *  A reference naming no table comes out a member of the one source declaring it, as
         *  `CodeGeneratorContext::implicitColumnSource` writes it: over `FROM u JOIN v` an
         *  unqualified `y` of `v` alone is `&V::y`. A name no single source declares falls back to
         *  the FIRST source, the one the emitter settles into `structName`.
         */
        const SourceTableColumn* resolve(const AstNode& node) const;

        /**
         *  Whether SQLite reads the bare name `columnName` as a string literal in this scope — its
         *  "double-quoted string" misfeature: a double-quoted name no source of this FROM declares
         *  a column of is the string between the quotes. This is the rule
         *  `CodeGeneratorContext::columnAsStringLiteral` writes the name as a C++ string by,
         *  answered for this select's result columns from outside its scope — where no alias of
         *  the select is visible yet, so `SELECT 1 AS a, "a"` reads 'a' as well. A CTE declares the
         *  columns its definition names. A source whose columns the batch does not say — a CTE with
         *  a `*` or an unnamed expression, a derived table, a table it never declared — may declare
         *  the name, and so may the query around a subquery, so a scope with either reads the name
         *  as a column.
         */
        bool readsAsStringLiteral(std::string_view columnName) const;

        /** `resolve` as a resolver; this object has to outlive every call of the answer. */
        ReferencedColumnResolver resolver() const;

        /**
         *  Whether a reference node names a column of a source this select's FROM reaches through
         *  a LEFT JOIN, which fills the columns of that source with NULLs in a row with no match:
         *  over `FROM t LEFT JOIN u ON u.id = t.a` a NOT NULL `u.y` is NULL where no `u` matches,
         *  and so is the unqualified `y` only `u` declares. A name several sources declare is the
         *  error SQLite answers it with, and a name no source of the batch declares is not known
         *  to be one, so both answer no.
         */
        bool readsNullExtendedRow(const AstNode& node) const;

        /**
         *  The field a reference to a column of a CTE this FROM brings in by a LEFT JOIN is read
         *  through (`CodeGeneratorContext::cteColumnFields`), and `nullptr` for any other node. The
         *  emitter writes such a column `column<cte_0>(&U::x)` and types it by that field, which
         *  the resolver of the emitter does not answer for a CTE: over `FROM t LEFT JOIN c` a NOT
         *  NULL `c.x` is the one column of the CTE this scope knows to be NULL in a row with no
         *  match.
         */
        const SourceTableColumn* nullExtendedCteSourceColumn(const AstNode& node) const;

        /**
         *  The field a reference to a column of any CTE this FROM reads is read through
         *  (`CodeGeneratorContext::cteColumnFields`), LEFT JOIN or not, and `nullptr` for any other
         *  node. `resolve` leaves a CTE column of a plain FROM unresolved — the emitter types
         *  `column<cte_0>(&U::x)` by itself — while the widening of a compound has to name the type
         *  of every arm: `c.x FROM t LEFT JOIN c UNION ALL x FROM c` reads the NULL of the first arm
         *  through the `int64_t` field of the second (card 739).
         */
        const SourceTableColumn* cteSourceColumn(const AstNode& node) const;

        /**
         *  `resolve`, and where it answers none `cteSourceColumn`, as a resolver: what types the
         *  value a column reads back, a column of a CTE included, where `resolver` answers only what
         *  the emitter resolves itself. A scalar subquery over `FROM c` reads the NULL of no row
         *  through the NOT NULL field of `c.x` (card 766), and the widening of a compound names the
         *  type of every arm (card 739). This object has to outlive every call of the answer.
         */
        ReferencedColumnResolver fieldResolver() const;

        /** `readsNullExtendedRow` as a callable; this object has to outlive every call of the answer. */
        NullExtendedReference nullExtension() const;

        /** The schema tables this scope reads, in FROM order — what a `SELECT *` expands over. */
        const std::vector<std::string>& sourceNames() const;

        /** Whether the `sourceIndex`-th of `sourceNames` is brought in by a LEFT JOIN. */
        bool sourceReadsNullExtendedRow(size_t sourceIndex) const;

        /** Whether the source `qualifier` names — its alias, or else its name — is brought in by a LEFT JOIN. */
        bool qualifierReadsNullExtendedRow(std::string_view qualifier) const;

        /** The source an alias of this scope stands for, and `alias` itself where it names none. */
        std::string_view sourceForAlias(std::string_view alias) const;

      private:
        /**
         *  The rowid alias the row id `columnName` of the source aliased `alias` is written as —
         *  `CodeGeneratorContext::aliasRowIdColumn` — and `nullptr` where `alias` names no aliased
         *  source of this FROM or the table has no rowid alias.
         */
        const SourceTableColumn* aliasRowIdColumn(std::string_view alias, std::string_view columnName) const;
        /**
         *  The field a column `columnName` of a CTE of this FROM is read through where the CTE
         *  noted it null-extended (`CodeGeneratorContext::nullExtendedCteColumns`) — the one
         *  column of a CTE this scope knows the type of — and `nullptr` for any other.
         */
        const SourceTableColumn* nullExtendedCteColumn(std::string_view columnName) const;
        /**
         *  `cteSourceColumn`, and with `nullExtendedOnly` `nullExtendedCteSourceColumn`: a name
         *  several CTEs of this FROM name, or one of a CTE no LEFT JOIN brings in, answers none.
         */
        const SourceTableColumn* cteSourceColumn(const AstNode& node, bool nullExtendedOnly) const;

        const CodeGeneratorContext& context;
        ReferencedColumnResolver enclosingResolver;
        NullExtendedReference enclosingNullExtension;
        /** The sources as `CodeGeneratorContext::scopeDeclaresColumn` reads them. */
        ColumnNameScope columnNameScope;
        /** Source names in FROM order, quotes stripped, the ones no schema table can answer left out. */
        std::vector<std::string> sources;
        /** Per entry of `sources`, whether a LEFT JOIN reaches it. */
        std::vector<bool> sourcesNullExtended;
        /** Normalized names a qualifier names a source of this FROM by — an alias where one is given. */
        std::set<std::string> qualifierNames;
        /** The ones of `qualifierNames` naming a source a LEFT JOIN reaches. */
        std::set<std::string> nullExtendedQualifierNames;
        /** Normalized alias → the source name it stands for. */
        std::map<std::string, std::string> sourceByAlias;
        /** Normalized keys of the CTEs this FROM reads, in FROM order. */
        std::vector<std::string> cteSources;
        /** The keys of `cteSources` a LEFT JOIN brings in. */
        std::set<std::string> nullExtendedCteSources;
        /** Normalized qualifier — an alias where one is given — → the key of the CTE it names. */
        std::map<std::string, std::string> cteByQualifier;
        /** Normalized names — sources and their aliases both — that name no schema table. */
        std::set<std::string> opaqueNames;
        /** The source a reference naming no table comes out a member of, where there is one. */
        std::optional<std::string> implicitSource;
        /** The alias the FROM gives `implicitSource`, where it gives one. */
        std::optional<std::string> implicitSourceAlias;
    };

}  // namespace sqlite2orm
