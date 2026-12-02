#include "constant_nullness.h"

#include <sqlite2orm/ast_expr.h>

namespace sqlite2orm {

    ConstantNullness constantNullness(const AstNode& expression) {
        if (dynamic_cast<const NullLiteralNode*>(&expression)) {
            return ConstantNullness::null;
        }
        if (dynamic_cast<const IntegerLiteralNode*>(&expression) || dynamic_cast<const RealLiteralNode*>(&expression) ||
            dynamic_cast<const StringLiteralNode*>(&expression) || dynamic_cast<const BoolLiteralNode*>(&expression) ||
            dynamic_cast<const BlobLiteralNode*>(&expression) ||
            dynamic_cast<const CurrentDatetimeLiteralNode*>(&expression) ||
            dynamic_cast<const IsNullNode*>(&expression) || dynamic_cast<const IsNotNullNode*>(&expression)) {
            return ConstantNullness::notNull;
        }
        if (auto* cast = dynamic_cast<const CastNode*>(&expression)) {
            return constantNullness(*cast->operand);
        }
        if (auto* collate = dynamic_cast<const CollateNode*>(&expression)) {
            return constantNullness(*collate->operand);
        }
        if (auto* unaryOperator = dynamic_cast<const UnaryOperatorNode*>(&expression)) {
            return constantNullness(*unaryOperator->operand);
        }
        auto* binaryOperator = dynamic_cast<const BinaryOperatorNode*>(&expression);
        if (!binaryOperator) {
            return ConstantNullness::unknown;
        }
        switch (binaryOperator->binaryOperator) {
            case BinaryOperator::isOp:
            case BinaryOperator::isNot:
            case BinaryOperator::isDistinctFrom:
            case BinaryOperator::isNotDistinctFrom:
                return ConstantNullness::notNull;
            case BinaryOperator::jsonArrow:
            case BinaryOperator::jsonArrow2:
                return ConstantNullness::unknown;
            default:
                break;
        }
        const ConstantNullness lhs = constantNullness(*binaryOperator->lhs);
        const ConstantNullness rhs = constantNullness(*binaryOperator->rhs);
        if (binaryOperator->binaryOperator == BinaryOperator::logicalAnd ||
            binaryOperator->binaryOperator == BinaryOperator::logicalOr) {
            return lhs == rhs ? lhs : ConstantNullness::unknown;
        }
        if (lhs == ConstantNullness::null || rhs == ConstantNullness::null) {
            return ConstantNullness::null;
        }
        if (lhs == ConstantNullness::unknown || rhs == ConstantNullness::unknown) {
            return ConstantNullness::unknown;
        }
        if (binaryOperator->binaryOperator == BinaryOperator::divide ||
            binaryOperator->binaryOperator == BinaryOperator::modulo) {
            return ConstantNullness::unknown;
        }
        return ConstantNullness::notNull;
    }

}  // namespace sqlite2orm
