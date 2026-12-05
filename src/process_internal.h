#pragma once

#include <sqlite2orm/process.h>

#include "codegen_context.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace sqlite2orm {

    /**
     *  Same as processSql(), with a registry of known table columns injected into the code
     *  generator so CREATE VIEW statements can infer struct field types, and the names of those
     *  tables declared WITHOUT ROWID. Internal to the library;
     *  public callers get the registry built automatically (processMultiSql, processSqliteSchema).
     */
    ProcessSqlResult
    processSqlWithSourceTables(std::string_view sql,
                               const CodeGenPolicy* policy,
                               const std::map<std::string, std::vector<SourceTableColumn>>& sourceTables,
                               const std::set<std::string>& sourceTablesWithoutRowid);

}  // namespace sqlite2orm
