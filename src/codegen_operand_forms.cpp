#include "codegen_utils.h"
#include "codegen_forms.h"

#include <sqlite2orm/utils.h>

#include <optional>

namespace sqlite2orm {
    namespace {
        /**
         *  Whether the call generates one of the types sqlite_orm keeps out of its operand traits:
         *  a window function, each generated as an aggregate of its own, and a MATCH in its
         *  function spelling, generated as `match_t`. A `filter()` and an `over()` wrap whatever
         *  they are called on into a `filtered_aggregate_function_t` and an `over_t`, which are
         *  out of them too.
         */
        bool functionCallGeneratesUnrecognizedOperand(const FunctionCallNode& functionCall) {
            if (functionCall.over != nullptr || functionCall.filterWhere != nullptr) {
                return true;
            }
            const SqliteOrmFunctionForm* form = sqliteOrmFunctionForm(toLowerAscii(functionCall.name));
            return form != nullptr &&
                   (form->kind == SqliteOrmFormKind::windowFunction || form->kind == SqliteOrmFormKind::matchFunction);
        }

        /**
         *  Whether the call generates a built-in function the way the headers spell it on every
         *  compiler. sqlite_orm declares the built-ins twice: under `SQLITE_ORM_WITH_CPP20_ALIASES`
         *  — consteval, concepts and class-type template arguments, which g++ has and Apple clang
         *  lacks `consteval` for — a call builds a `builtin_function_call`, and everywhere else it
         *  builds the legacy `builtin_function_t` / `built_in_aggregate_function_t`. Only the
         *  former is an operator argument; the legacy ones are arithmetic operands and nothing
         *  more. A `func<…>()` call, a `count(*)` and the argument-less `count()` are the same on
         *  both paths and are operator arguments on both.
         */
        bool functionCallGeneratesBuiltinFunction(const FunctionCallNode& functionCall) {
            const std::optional<SqliteOrmFunctionForm> form = resolveFunctionCallForm(functionCall, true);
            return form && (form->kind == SqliteOrmFormKind::builtinScalar ||
                            form->kind == SqliteOrmFormKind::builtinAggregate);
        }
    }

    bool isNumericLiteral(const AstNode& astNode) {
        return dynamic_cast<const IntegerLiteralNode*>(&astNode) || dynamic_cast<const RealLiteralNode*>(&astNode);
    }

    bool numericLiteralRejectsFoldedSign(const AstNode& astNode) {
        auto* integerLiteral = dynamic_cast<const IntegerLiteralNode*>(&astNode);
        return integerLiteral && hexLiteralIsInt64Min(integerLiteral->value);
    }

    std::string_view sqlPredicateLooserThanMinus(const AstNode& astNode) {
        // sqlite_orm parenthesizes the operands of a binary operator it serializes, and everything
        // else an expression can be — a literal, a column, a function call, CAST, CASE, a subquery,
        // `~x` — is a term SQLite reads as one unit. These predicates are the exception: they come
        // out bare and bind looser than `-`, so `0 - a BETWEEN 1 AND 9` would read as
        // `(0 - a) BETWEEN 1 AND 9` rather than as the negation it stands for. A COLLATE over one
        // changes nothing here: it is dropped, and the predicate is what the operand generates.
        const AstNode& generatedNode = generatedOperandNode(astNode);
        if (dynamic_cast<const InNode*>(&generatedNode)) {
            return "IN";
        }
        if (dynamic_cast<const BetweenNode*>(&generatedNode)) {
            return "BETWEEN";
        }
        if (dynamic_cast<const LikeNode*>(&generatedNode)) {
            return "LIKE";
        }
        if (dynamic_cast<const GlobNode*>(&generatedNode)) {
            return "GLOB";
        }
        if (dynamic_cast<const MatchNode*>(&generatedNode)) {
            return "MATCH";
        }
        if (dynamic_cast<const IsNullNode*>(&generatedNode)) {
            return "IS NULL";
        }
        if (dynamic_cast<const IsNotNullNode*>(&generatedNode)) {
            return "IS NOT NULL";
        }
        if (auto* unaryOp = dynamic_cast<const UnaryOperatorNode*>(&generatedNode)) {
            if (unaryOp->unaryOperator == UnaryOperator::logicalNot) {
                return "NOT";
            }
        }
        return {};
    }

    bool generatesSqliteOrmCondition(const AstNode& astNode) {
        // A COLLATE and a unary plus generate their operand and nothing else, so the sqlite_orm
        // node standing here is the one the operand generates.
        const AstNode& generatedNode = generatedOperandNode(astNode);
        if (auto* binaryOperator = dynamic_cast<const BinaryOperatorNode*>(&generatedNode)) {
            switch (binaryOperator->binaryOperator) {
                case BinaryOperator::equals:
                case BinaryOperator::notEquals:
                case BinaryOperator::lessThan:
                case BinaryOperator::lessOrEqual:
                case BinaryOperator::greaterThan:
                case BinaryOperator::greaterOrEqual:
                case BinaryOperator::isOp:
                case BinaryOperator::isNot:
                case BinaryOperator::isDistinctFrom:
                case BinaryOperator::isNotDistinctFrom:
                case BinaryOperator::logicalAnd:
                    // A comparison and an IS are a `binary_condition`, `&&` an `and_condition_t`.
                    return true;
                case BinaryOperator::logicalOr:
                    // An OR is an `or_condition_t` either way: `or_()` builds one whatever its operands
                    // are, and the `or` spelling is only generated when one of them is a condition.
                    return true;
                default:
                    // The arithmetic, bitwise and concatenation operators build a `binary_operator`,
                    // and the JSON arrows a `json_extract()` call.
                    return false;
            }
        }
        if (auto* unaryOperator = dynamic_cast<const UnaryOperatorNode*>(&generatedNode)) {
            // `not x` is a `negated_condition_t`; a negation generates a subtraction from zero and
            // `~x` a `bitwise_not_t`, neither of them a condition.
            return unaryOperator->unaryOperator == UnaryOperator::logicalNot;
        }
        // MATCH is the one predicate missing here on purpose: `match_t` derives from nothing, so
        // sqlite_orm does not count it as a condition either.
        return dynamic_cast<const InNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const BetweenNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const LikeNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const GlobNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const IsNullNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const IsNotNullNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const ExistsNode*>(&generatedNode) != nullptr;
    }

    bool generatesSqliteOrmOperatorArgument(const AstNode& astNode) {
        // A COLLATE and a unary plus generate their operand and nothing else, so the sqlite_orm
        // node standing here is the one the operand generates.
        const AstNode& generatedNode = generatedOperandNode(astNode);
        if (auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedNode)) {
            // A built-in is one only where the headers take their C++20 path, and the generated
            // code has to compile on the compilers that do not.
            return !functionCallGeneratesUnrecognizedOperand(*functionCall) &&
                   !functionCallGeneratesBuiltinFunction(*functionCall);
        }
        // The JSON arrows are generated as a `json_extract()` call, a built-in function like any
        // other, and every other operator builds a `binary_operator` or a `binary_condition`.
        return dynamic_cast<const CastNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const CaseNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const NewRefNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const OldRefNode*>(&generatedNode) != nullptr ||
               dynamic_cast<const ExcludedRefNode*>(&generatedNode) != nullptr;
    }

    bool generatesSqliteOrmOperandOrBindable(const AstNode& astNode) {
        const AstNode& generatedNode = generatedOperandNode(astNode);
        if (auto* functionCall = dynamic_cast<const FunctionCallNode*>(&generatedNode)) {
            return !functionCallGeneratesUnrecognizedOperand(*functionCall);
        }
        // `match_t` derives from nothing, and the CURRENT_* literals are generated as
        // `current_date()` / `current_time()` / `current_timestamp()`, types of their own that no
        // operand trait names. Everything else the expression generator emits is a member
        // pointer, a bindable value, an arithmetic or bitwise operator, a concatenation, a
        // condition, an operator argument, a scalar subquery or a compound operator.
        return dynamic_cast<const MatchNode*>(&generatedNode) == nullptr &&
               dynamic_cast<const CurrentDatetimeLiteralNode*>(&generatedNode) == nullptr;
    }

    bool binaryOperatorNeedsCallSpelling(const BinaryOperatorNode& binaryOperatorNode) {
        switch (binaryOperatorNode.binaryOperator) {
            case BinaryOperator::logicalOr:
                // `operator||` builds the `or_condition_t` only when one of its operands is a condition.
                if (!generatesSqliteOrmCondition(*binaryOperatorNode.lhs) &&
                    !generatesSqliteOrmCondition(*binaryOperatorNode.rhs)) {
                    return true;
                }
                break;
            case BinaryOperator::concatenate: {
                // …and the `conc_t` only when neither of them is. `||` binds tighter than every other
                // SQL operator, so a predicate operand is delimited with a CAST already — it is the
                // grouping the serialized SQL needs — and a `cast_t` is not a condition any more. What
                // is left is the conditions sqlite_orm serializes as one term of their own: the
                // comparisons, AND, OR and EXISTS.
                auto operandStaysCondition = [](const AstNode& operand) {
                    return generatesSqliteOrmCondition(operand) &&
                           serializedSqlPrecedenceAsBinaryOperand(operand) == kSqlPrecedenceTerm;
                };
                if (operandStaysCondition(*binaryOperatorNode.lhs) || operandStaysCondition(*binaryOperatorNode.rhs)) {
                    return true;
                }
                break;
            }
            default:
                return false;
        }
        // An operand spelled as a call of the same operator takes the rest of the chain with it, so
        // that one chain is spelled one way throughout: `1 OR 0 OR a = 1` comes out as
        // `or_(or_(1, 0), c(&User::a) == 1)` rather than as `or_(1, 0) or c(&User::a) == 1`.
        auto operandNeedsCallSpelling = [&](const AstNode& operand) {
            auto* binaryOperand = dynamic_cast<const BinaryOperatorNode*>(&generatedOperandNode(operand));
            return binaryOperand != nullptr && binaryOperand->binaryOperator == binaryOperatorNode.binaryOperator &&
                   binaryOperatorNeedsCallSpelling(*binaryOperand);
        };
        return operandNeedsCallSpelling(*binaryOperatorNode.lhs) || operandNeedsCallSpelling(*binaryOperatorNode.rhs);
    }

    NegationForm negationFormFor(const AstNode& operandAsWritten) {
        // SQLite's parser folds the sign into the literal the minus stands directly over — through
        // parentheses and through a unary plus, but NOT through a COLLATE: `-(0x8000000000000000)`
        // and `-+0x8000000000000000` are both the `hex literal too big` it refuses, while
        // `-(0x8000000000000000 COLLATE BINARY)` is a negation it computes (9.22337203685478e+18,
        // checked against sqlite3 3.51). So the literal a sign is folded into is the operand with
        // the pluses taken off, and a COLLATE over one keeps the subtraction form.
        const AstNode& operand = withoutUnaryPluses(operandAsWritten);
        if (isNumericLiteral(operand)) {
            return numericLiteralRejectsFoldedSign(operand) ? NegationForm::zeroMinusSubtraction
                                                            : NegationForm::foldedIntoConstant;
        }
        if (generatesFoldedNegation(operand)) {
            // The operand is itself a constant with a sign already folded in, so C++ folds this
            // sign too: `- - -3` is the constant `-(-(-3))`.
            return NegationForm::foldedIntoConstant;
        }
        return sqlPredicateLooserThanMinus(operand).empty() ? NegationForm::zeroMinusSubtraction
                                                            : NegationForm::unaryOverPredicate;
    }

    namespace {
        /** The form a node's own negation takes, for a node that is not a negation at all. */
        std::optional<NegationForm> formOfNegationNode(const AstNode& astNode) {
            auto* unaryOp = dynamic_cast<const UnaryOperatorNode*>(&generatedOperandNode(astNode));
            if (!unaryOp || unaryOp->unaryOperator != UnaryOperator::minus) {
                return std::nullopt;
            }
            return negationFormFor(*unaryOp->operand);
        }
    }

    bool generatesFoldedNegation(const AstNode& astNode) {
        return formOfNegationNode(astNode) == NegationForm::foldedIntoConstant;
    }

    bool generatesZeroMinusSubtraction(const AstNode& astNode) {
        return formOfNegationNode(astNode) == NegationForm::zeroMinusSubtraction;
    }

    bool generatesBoundValue(const AstNode& astNode) {
        const AstNode& generatedNode = generatedOperandNode(astNode);
        return generatesFoldedNegation(generatedNode) || dynamic_cast<const IntegerLiteralNode*>(&generatedNode) ||
               dynamic_cast<const RealLiteralNode*>(&generatedNode) ||
               dynamic_cast<const StringLiteralNode*>(&generatedNode) ||
               dynamic_cast<const NullLiteralNode*>(&generatedNode) ||
               dynamic_cast<const BoolLiteralNode*>(&generatedNode) ||
               dynamic_cast<const BlobLiteralNode*>(&generatedNode);
    }

}  // namespace sqlite2orm
