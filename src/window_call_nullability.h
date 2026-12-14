#pragma once

#include "codegen_utils.h"

#include <sqlite2orm/ast_expr.h>

#include <optional>

namespace sqlite2orm {

    /**
     *  Whether a window call — one spelled with OVER — can answer NULL, where the window is what
     *  decides it. `row_number`, `rank`, `dense_rank`, `percent_rank`, `cume_dist` and `ntile` are
     *  never NULL. `lag`, `lead`, `first_value`, `last_value` and `nth_value` answer their value
     *  argument, so they are NULL where `operandMayBeNull` says that argument is, and where the
     *  row or the frame they read holds none to answer. An aggregate run as a window answers over
     *  its frame what it answers over a group, so it answers `std::nullopt`: the rule of a plain
     *  call decides it. The model of a SELECT result column and that of a view's field both ask
     *  this, each with the scope it resolves an operand in.
     */
    std::optional<bool> windowCallMayAnswerNull(const FunctionCallNode& functionCall,
                                                const NullExtendedReference& operandMayBeNull);

}  // namespace sqlite2orm
