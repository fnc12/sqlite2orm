#include "parser_tests_common.hpp"

using namespace sqlite2orm::parser_test_helpers;

namespace {

    /** `SELECT n FROM (SELECT 1 AS n)` with the derived table aliased `alias` (none when empty). */
    std::unique_ptr<SelectNode> selectFromDerived(std::optional<std::string> alias) {
        auto innerSelect = std::make_unique<SelectNode>(SourceLocation{});
        innerSelect->columns = {SelectColumn{makeSharedNode<IntegerLiteralNode>("1"), "n"}};
        FromTableClause derivedTable;
        derivedTable.derivedSelect = std::shared_ptr<AstNode>(std::move(innerSelect));
        derivedTable.alias = std::move(alias);
        auto outerSelect = std::make_unique<SelectNode>(SourceLocation{});
        outerSelect->columns = {SelectColumn{makeSharedNode<ColumnRefNode>("n"), ""}};
        outerSelect->fromClause = {FromClauseItem{JoinKind::none, std::move(derivedTable), nullptr, {}}};
        return outerSelect;
    }

    /** `<derived select> <compoundOperator> SELECT 2`, the derived table left without an alias. */
    CompoundSelectNode compoundAfterUnaliasedDerived(CompoundSelectOperator compoundOperator) {
        auto secondArm = std::make_unique<SelectNode>(SourceLocation{});
        secondArm->columns = {SelectColumn{makeSharedNode<IntegerLiteralNode>("2"), ""}};
        std::vector<AstNodePointer> arms;
        arms.push_back(selectFromDerived(std::nullopt));
        arms.push_back(std::move(secondArm));
        return CompoundSelectNode(std::move(arms), {compoundOperator}, SourceLocation{});
    }

}  // namespace

TEST_CASE("parser: FROM derived table with AS alias") {
    auto parseResult = parse("SELECT n FROM (SELECT 1 AS n) AS t");
    REQUIRE(parseResult);
    auto innerSelect = std::make_unique<SelectNode>(SourceLocation{});
    innerSelect->columns = {SelectColumn{makeSharedNode<IntegerLiteralNode>("1"), "n"}};
    FromTableClause derivedTable;
    derivedTable.derivedSelect = std::shared_ptr<AstNode>(std::move(innerSelect));
    derivedTable.alias = "t";
    SelectNode expected(SourceLocation{});
    expected.columns = {SelectColumn{makeSharedNode<ColumnRefNode>("n"), ""}};
    expected.fromClause = {FromClauseItem{JoinKind::none, std::move(derivedTable), nullptr, {}}};
    REQUIRE(requireNode<SelectNode>(parseResult) == expected);
}

TEST_CASE("parser: FROM derived table implicit alias") {
    auto parseResult = parse("SELECT n FROM (SELECT 1 AS n) t");
    REQUIRE(parseResult);
    auto innerSelect = std::make_unique<SelectNode>(SourceLocation{});
    innerSelect->columns = {SelectColumn{makeSharedNode<IntegerLiteralNode>("1"), "n"}};
    FromTableClause derivedTable;
    derivedTable.derivedSelect = std::shared_ptr<AstNode>(std::move(innerSelect));
    derivedTable.alias = "t";
    SelectNode expected(SourceLocation{});
    expected.columns = {SelectColumn{makeSharedNode<ColumnRefNode>("n"), ""}};
    expected.fromClause = {FromClauseItem{JoinKind::none, std::move(derivedTable), nullptr, {}}};
    REQUIRE(requireNode<SelectNode>(parseResult) == expected);
}

TEST_CASE("parser: FROM comma base table and derived") {
    auto parseResult = parse("SELECT 1 FROM users, (SELECT 2) s");
    REQUIRE(parseResult);
    const auto& sel = requireNode<SelectNode>(parseResult);
    REQUIRE(sel.fromClause.size() == 2);
    REQUIRE(sel.fromClause.at(0).table.tableName == "users");
    REQUIRE(sel.fromClause.at(0).table.derivedSelect == nullptr);
    REQUIRE(sel.fromClause.at(1).table.derivedSelect != nullptr);
    REQUIRE(sel.fromClause.at(1).table.alias == "s");
    REQUIRE(sel.fromClause.at(1).leadingJoin == JoinKind::crossJoin);
}

TEST_CASE("parser: compound operator after a derived table with no alias") {
    REQUIRE(requireNode<CompoundSelectNode>(parse("SELECT n FROM (SELECT 1 AS n) UNION SELECT 2")) ==
            compoundAfterUnaliasedDerived(CompoundSelectOperator::unionDistinct));
    REQUIRE(requireNode<CompoundSelectNode>(parse("SELECT n FROM (SELECT 1 AS n) UNION ALL SELECT 2")) ==
            compoundAfterUnaliasedDerived(CompoundSelectOperator::unionAll));
    REQUIRE(requireNode<CompoundSelectNode>(parse("SELECT n FROM (SELECT 1 AS n) EXCEPT SELECT 2")) ==
            compoundAfterUnaliasedDerived(CompoundSelectOperator::except));
    REQUIRE(requireNode<CompoundSelectNode>(parse("SELECT n FROM (SELECT 1 AS n) INTERSECT SELECT 2")) ==
            compoundAfterUnaliasedDerived(CompoundSelectOperator::intersect));
}

TEST_CASE("parser: WINDOW clause after a derived table with no alias") {
    auto parseResult = parse("SELECT n FROM (SELECT 1 AS n) WINDOW w AS ()");
    REQUIRE(parseResult);
    auto expected = selectFromDerived(std::nullopt);
    NamedWindowDefinition namedWindow;
    namedWindow.name = "w";
    namedWindow.definition = std::make_unique<OverClause>();
    expected->namedWindows.push_back(std::move(namedWindow));
    REQUIRE(requireNode<SelectNode>(parseResult) == *expected);
}

TEST_CASE("parser: derived table aliased with a keyword SQLite takes for a name") {
    REQUIRE(requireNode<SelectNode>(parse("SELECT n FROM (SELECT 1 AS n) key")) == *selectFromDerived("key"));
    REQUIRE(requireNode<SelectNode>(parse("SELECT n FROM (SELECT 1 AS n) window")) == *selectFromDerived("window"));
    REQUIRE(requireNode<SelectNode>(parse("SELECT n FROM (SELECT 1 AS n) 's'")) == *selectFromDerived("'s'"));
}
