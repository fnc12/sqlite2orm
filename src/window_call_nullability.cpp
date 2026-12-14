#include "window_call_nullability.h"
#include "codegen_forms.h"

#include <sqlite2orm/utils.h>

#include <string>
#include <string_view>

namespace sqlite2orm {

    namespace {

        /**
         *  Whether a call of `lag`, `lead`, `first_value`, `last_value` or `nth_value` can answer
         *  NULL over a value argument that holds none. Checked against sqlite3 3.51 over a NOT NULL
         *  column: `lag(b)` and `lead(b)` are NULL where the row they reach lies outside the
         *  partition, and `lag(b, 1, 0)` answers its default there instead — NULL only where the
         *  default is one, `lag(b, NULL, 0)` included. `first_value(b)` and `last_value(b)` are NULL
         *  over an empty frame, which only a frame spelled out can be — `ROWS BETWEEN 2 PRECEDING
         *  AND 1 PRECEDING` on the first row, `EXCLUDE CURRENT ROW` — while the default frame always
         *  holds the current row. A named window may carry a frame of its own, so it is not taken
         *  for the default one. `nth_value(b, N)` is NULL where the frame holds fewer than N rows,
         *  so only `nth_value(b, 1)` over the default frame answers a value always.
         */
        bool windowValueCallMayAnswerNull(const FunctionCallNode& functionCall,
                                          std::string_view functionLower,
                                          const NullExtendedReference& operandMayBeNull) {
            if (functionLower == "lag" || functionLower == "lead") {
                if (functionCall.arguments.size() < 3 || !functionCall.arguments.at(2)) {
                    return true;
                }
                return operandMayBeNull(*functionCall.arguments.at(2));
            }
            const bool frameHoldsTheCurrentRow = !functionCall.over->namedWindow && !functionCall.over->frame;
            if (!frameHoldsTheCurrentRow) {
                return true;
            }
            if (functionLower == "nth_value") {
                const AstNode* position =
                    functionCall.arguments.size() >= 2 ? functionCall.arguments.at(1).get() : nullptr;
                auto* integerLiteral = dynamic_cast<const IntegerLiteralNode*>(position);
                return integerLiteral == nullptr || integerLiteral->value != "1";
            }
            return false;
        }

    }  // namespace

    std::optional<bool> windowCallMayAnswerNull(const FunctionCallNode& functionCall,
                                                const NullExtendedReference& operandMayBeNull) {
        const std::string functionLower = toLowerAscii(functionCall.name);
        if (functionLower == "first_value" || functionLower == "lag" || functionLower == "last_value" ||
            functionLower == "lead" || functionLower == "nth_value") {
            if (functionCall.arguments.empty() || !functionCall.arguments.front()) {
                return false;
            }
            return windowValueCallMayAnswerNull(functionCall, functionLower, operandMayBeNull) ||
                   operandMayBeNull(*functionCall.arguments.front());
        }
        const SqliteOrmFunctionForm* form = sqliteOrmFunctionForm(functionLower);
        if (form != nullptr && form->kind == SqliteOrmFormKind::windowFunction) {
            return false;
        }
        return std::nullopt;
    }

}  // namespace sqlite2orm
