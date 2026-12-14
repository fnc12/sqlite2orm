#pragma once

#include "inferred_field_type.h"
#include "select_scope_columns.h"
#include <sqlite2orm/ast.h>

#include <optional>
#include <string_view>

namespace sqlite2orm {

    class CodeGeneratorContext;

    /** Resolves view SELECT output expressions to C++ field types using tables known to the context. */
    struct ViewFieldTypeInferrer {
        const CodeGeneratorContext& context;
        /** The sources the view's own SELECT names, which is the scope its expressions read. */
        SelectScopeColumns scope;

        explicit ViewFieldTypeInferrer(const CodeGeneratorContext& context, const SelectNode& selectNode);

        const SourceTableColumn* resolveQualified(std::string_view tableOrAlias, std::string_view columnName) const;
        const SourceTableColumn* resolveUnqualified(std::string_view columnName) const;
        std::optional<InferredFieldType> inferFunctionCall(const FunctionCallNode& functionCall) const;
        std::optional<InferredFieldType> infer(const AstNode& node) const;
        /**
         *  The field a result column of the view's SELECT is read back through: `infer`, made
         *  nullable wherever SQLite can answer the expression with NULL. Whether it can is
         *  `expressionMayBeNull` with a reference asked against this scope, and a window call by
         *  `windowCallMayAnswerNull` — the model a SELECT result column is widened by. `a + 1` and
         *  `c || 'x'` over a nullable `a` and `c` are NULL in the row they are NULL in, and a field
         *  left plain read that row back as 0 and "", while `row_number() OVER (…)` is never NULL.
         */
        std::optional<InferredFieldType> inferColumn(const AstNode& node) const;
        /**
         *  Whether a reference node reads a NULL in this scope: a column the scope resolves holds
         *  one where it is not declared NOT NULL or a LEFT JOIN reaches its source, a name SQLite
         *  reads as a string literal holds none, and a name the scope knows no column of may.
         */
        bool referenceMayBeNull(const AstNode& node) const;
    };

}  // namespace sqlite2orm
