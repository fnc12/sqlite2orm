#pragma once

#include <string>

namespace sqlite2orm {

    /**
     *  The virtual table an ordinary table of `sqlite_master` is the storage of, as the schema
     *  names it, and the module behind it, normalized.
     */
    struct ShadowTableOwner {
        std::string virtualTableName;
        std::string moduleName;
    };

}  // namespace sqlite2orm
