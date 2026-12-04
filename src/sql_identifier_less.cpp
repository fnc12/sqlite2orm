#include "sql_identifier_less.h"

#include "codegen_utils.h"

namespace sqlite2orm {

    bool SqlIdentifierLess::operator()(std::string_view left, std::string_view right) const {
        return normalizeSqlIdentifier(left) < normalizeSqlIdentifier(right);
    }

}  // namespace sqlite2orm
