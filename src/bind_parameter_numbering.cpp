#include "bind_parameter_numbering.h"

#include <climits>
#include <string_view>
#include <unordered_map>

namespace sqlite2orm {

    namespace {
        /**
         *  The NNN of a `?NNN`, held at `INT_MAX / 2` past that: SQLite refuses anything past
         *  ?32766, and a number written longer than an `int` holds must not wrap around to an index
         *  some other parameter has.
         */
        int numberedIndex(std::string_view digits) {
            constexpr int ceiling = INT_MAX / 2;
            int index = 0;
            for (char digit: digits) {
                index = index * 10 + (digit - '0');
                if (index > ceiling) {
                    return ceiling;
                }
            }
            return index;
        }
    }

    void BindParameterNumbering::reset(const std::vector<Token>& tokens) {
        this->indexByTokenPosition.assign(tokens.size(), 0);
        std::unordered_map<std::string_view, int> indexByName;
        int highestIndex = 0;
        for (size_t tokenPosition = 0; tokenPosition < tokens.size(); ++tokenPosition) {
            const Token& token = tokens[tokenPosition];
            if (token.type != TokenType::bindParameter || token.value.empty()) {
                continue;
            }
            int index = 0;
            if (token.value == "?") {
                index = ++highestIndex;
            } else if (token.value[0] == '?') {
                index = numberedIndex(token.value.substr(1));
                if (index > highestIndex) {
                    highestIndex = index;
                }
            } else {
                auto [found, inserted] = indexByName.try_emplace(token.value, highestIndex + 1);
                if (inserted) {
                    ++highestIndex;
                }
                index = found->second;
            }
            this->indexByTokenPosition[tokenPosition] = index;
        }
    }

    int BindParameterNumbering::indexAt(size_t tokenPosition) const {
        if (tokenPosition >= this->indexByTokenPosition.size()) {
            return 0;
        }
        return this->indexByTokenPosition[tokenPosition];
    }

}  // namespace sqlite2orm
