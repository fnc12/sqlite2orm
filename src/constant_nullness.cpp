#include "constant_nullness.h"

#include <sqlite2orm/ast_expr.h>

#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

namespace sqlite2orm {

    namespace {

        /**
         *  A bound on the magnitude of what `expression` gives, for a number, a TRUE or FALSE and `+`, `-` and `*`
         *  over them, or nothing where no bound is told or it nears the largest double. An infinity is how a
         *  NaN comes about, as `1e999 * 0` and `1e308 * 10 - 1e308 * 10` are NULL in SQLite, and a finite
         *  bound rules both out.
         */
        std::optional<double> magnitudeBound(const AstNode& expression) {
            constexpr double largestBound = 1e300;
            std::optional<double> bound;
            const std::string* number = nullptr;
            if (auto* integer = dynamic_cast<const IntegerLiteralNode*>(&expression)) {
                number = &integer->value;
            } else if (auto* real = dynamic_cast<const RealLiteralNode*>(&expression)) {
                number = &real->value;
            }
            if (number) {
                char* end = nullptr;
                const double value = std::strtod(number->c_str(), &end);
                if (!number->empty() && *end == '\0') {
                    bound = std::fabs(value);
                }
            } else if (auto* boolean = dynamic_cast<const BoolLiteralNode*>(&expression)) {
                bound = boolean->value ? 1.0 : 0.0;
            } else if (auto* unaryOperator = dynamic_cast<const UnaryOperatorNode*>(&expression)) {
                if (unaryOperator->unaryOperator == UnaryOperator::minus ||
                    unaryOperator->unaryOperator == UnaryOperator::plus) {
                    bound = magnitudeBound(*unaryOperator->operand);
                }
            } else if (auto* binaryOperator = dynamic_cast<const BinaryOperatorNode*>(&expression)) {
                const BinaryOperator op = binaryOperator->binaryOperator;
                if (op == BinaryOperator::add || op == BinaryOperator::subtract || op == BinaryOperator::multiply) {
                    const std::optional<double> lhs = magnitudeBound(*binaryOperator->lhs);
                    const std::optional<double> rhs = magnitudeBound(*binaryOperator->rhs);
                    if (lhs && rhs) {
                        bound = op == BinaryOperator::multiply ? *lhs * *rhs : *lhs + *rhs;
                    }
                }
            }
            if (bound && !(*bound <= largestBound)) {
                bound.reset();
            }
            return bound;
        }

    }  // namespace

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
        if ((binaryOperator->binaryOperator == BinaryOperator::add ||
             binaryOperator->binaryOperator == BinaryOperator::subtract ||
             binaryOperator->binaryOperator == BinaryOperator::multiply) &&
            !magnitudeBound(expression)) {
            return ConstantNullness::unknown;
        }
        return ConstantNullness::notNull;
    }

}  // namespace sqlite2orm
