#include "row_id_read_log.h"
#include "codegen_utils.h"

#include <algorithm>
#include <utility>

namespace sqlite2orm {

    size_t RowIdReadLog::openLevel() {
        return ++this->lastLevel;
    }

    void RowIdReadLog::recordLevelSources(size_t level, std::set<std::string> recordsets) {
        this->levelSources[level] = std::move(recordsets);
    }

    void RowIdReadLog::recordAliasRowId(AliasRowId read) {
        const auto earlier = std::find_if(this->aliasRowIds.begin(), this->aliasRowIds.end(), [&](const AliasRowId& r) {
            return r.reference == read.reference;
        });
        if (earlier != this->aliasRowIds.end()) {
            *earlier = std::move(read);
            return;
        }
        this->aliasRowIds.push_back(std::move(read));
    }

    void RowIdReadLog::recordCorrelatedRead(std::string structName, std::vector<size_t> levels, size_t intendedLevel) {
        if (levels.empty() || intendedLevel == 0 || levels.back() == intendedLevel) {
            return;
        }
        this->correlatedReads.push_back(CorrelatedRead{std::move(structName), std::move(levels), intendedLevel});
    }

    std::optional<size_t> RowIdReadLog::boundLevelIndex(const std::string& structName,
                                                        const std::vector<size_t>& levels) const {
        for (size_t index = levels.size(); index > 0; --index) {
            const auto sources = this->levelSources.find(levels[index - 1]);
            if (sources != this->levelSources.end() && sources->second.contains(structName)) {
                return index - 1;
            }
        }
        return std::nullopt;
    }

    bool RowIdReadLog::capturesCorrelatedRead(const AliasRowId& pin) const {
        // The plain table the FROM of the pin's query gets is where a reference written in that
        // query, or in a subquery of it, to the same table of an enclosing query resolves — it is
        // the nearer of the two.
        const size_t pinLevel = pin.levels.back();
        return std::any_of(this->correlatedReads.begin(), this->correlatedReads.end(), [&](const CorrelatedRead& read) {
            if (read.structName != pin.structName) {
                return false;
            }
            const std::optional<size_t> bound = this->boundLevelIndex(read.structName, read.levels);
            return bound && read.levels[*bound] == pinLevel && pinLevel != read.intendedLevel;
        });
    }

    std::vector<CodegenWarning> RowIdReadLog::takeWarnings() {
        std::vector<CodegenWarning> warnings;
        for (const auto& read: this->aliasRowIds) {
            const size_t intendedIndex = static_cast<size_t>(
                std::find(read.levels.begin(), read.levels.end(), read.intendedLevel) - read.levels.begin());
            const std::optional<size_t> bound = this->boundLevelIndex(read.structName, read.levels);
            std::string consequence;
            if (!bound) {
                consequence = ", which no FROM of the statement reads, and SQLite refuses the statement";
            } else if (*bound == intendedIndex) {
                consequence = ", which sqlite_orm reads as a source of its own beside the alias";
                if (this->capturesCorrelatedRead(read)) {
                    consequence += ", and a reference of the subquery to the row of an enclosing query reads this "
                                   "source in its place";
                }
            } else if (*bound > intendedIndex) {
                consequence = ", which the FROM of the subquery it is written in reads, so it is the row id of "
                              "that subquery's " +
                              read.tableName + ", not of the alias";
            } else {
                consequence = ", which the FROM of an enclosing query reads, so it is the row id of that query's " +
                              read.tableName + ", not of the alias";
            }
            warnings.push_back(sourceSpanWarning("sqlite_orm has no row id of a table alias: " + read.written +
                                                     " is written as " + read.code + " of plain table " +
                                                     read.tableName + consequence,
                                                 read.sourceSpan));
        }
        this->clear();
        return warnings;
    }

    void RowIdReadLog::clear() {
        this->levelSources.clear();
        this->aliasRowIds.clear();
        this->correlatedReads.clear();
    }

}  // namespace sqlite2orm
