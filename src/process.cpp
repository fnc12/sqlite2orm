#include <sqlite2orm/process.h>
#include <sqlite2orm/tokenizer.h>
#include <sqlite2orm/validator.h>

#include "code_span_builder.h"
#include "codegen_context.h"
#include "codegen_utils.h"

#include <optional>
#include <set>
#include "process_internal.h"

namespace sqlite2orm {

    namespace {

        /** Column registry from every CREATE TABLE in the batch, so views can infer field types. */
        std::map<std::string, std::vector<SourceTableColumn>>
        collectSourceTables(const std::vector<ParseResult>& parseResults) {
            std::map<std::string, std::vector<SourceTableColumn>> sourceTables;
            for (const ParseResult& parseResult: parseResults) {
                const auto* createTable = dynamic_cast<const CreateTableNode*>(parseResult.astNodePointer.get());
                if (!createTable) {
                    continue;
                }
                sourceTables[normalizeSqlIdentifier(stripIdentifierQuotes(createTable->tableName))] =
                    sourceTableColumnsFromCreateTable(*createTable);
            }
            return sourceTables;
        }

        /**
         *  Every name this batch creates a table, a virtual table or a view by, so that a
         *  reference to a name the batch never creates can be told apart from a reference to one
         *  it does. An `ALTER TABLE ... RENAME TO` is not among them — its tail is not modeled —
         *  and does not need to be: a batch generates a struct for the names it creates, so a
         *  name only a rename brings about has none either way.
         */
        std::set<std::string> collectSchemaObjectNames(const std::vector<ParseResult>& parseResults) {
            std::set<std::string> names;
            for (const ParseResult& parseResult: parseResults) {
                const AstNode* root = parseResult.astNodePointer.get();
                if (const auto* createTable = dynamic_cast<const CreateTableNode*>(root)) {
                    names.insert(normalizeSqlIdentifier(createTable->tableName));
                } else if (const auto* createVirtualTable = dynamic_cast<const CreateVirtualTableNode*>(root)) {
                    names.insert(normalizeSqlIdentifier(createVirtualTable->tableName));
                } else if (const auto* createView = dynamic_cast<const CreateViewNode*>(root)) {
                    names.insert(normalizeSqlIdentifier(createView->viewName));
                }
            }
            return names;
        }

        /** The WITHOUT ROWID tables of the batch, keyed as `collectSourceTables` keys their columns. */
        std::set<std::string> collectTablesWithoutRowid(const std::vector<ParseResult>& parseResults) {
            std::set<std::string> names;
            for (const ParseResult& parseResult: parseResults) {
                const auto* createTable = dynamic_cast<const CreateTableNode*>(parseResult.astNodePointer.get());
                if (createTable && createTable->withoutRowid) {
                    names.insert(normalizeSqlIdentifier(stripIdentifierQuotes(createTable->tableName)));
                }
            }
            return names;
        }

        /** The names of the virtual tables the batch creates, normalized. */
        std::set<std::string> collectVirtualTableNames(const std::vector<ParseResult>& parseResults) {
            std::set<std::string> names;
            for (const ParseResult& parseResult: parseResults) {
                const AstNode* root = parseResult.astNodePointer.get();
                if (const auto* createVirtualTable = dynamic_cast<const CreateVirtualTableNode*>(root)) {
                    names.insert(normalizeSqlIdentifier(createVirtualTable->tableName));
                }
            }
            return names;
        }

    }  // namespace

    ProcessSqlResult processSql(std::string_view sql) {
        return processSql(sql, nullptr);
    }

    ProcessSqlResult processSql(std::string_view sql, const CodeGenPolicy* policy) {
        return processSqlWithSourceTables(sql, policy, {}, {});
    }

    ProcessSqlResult
    processSqlWithSourceTables(std::string_view sql,
                               const CodeGenPolicy* policy,
                               const std::map<std::string, std::vector<SourceTableColumn>>& sourceTables,
                               const std::set<std::string>& sourceTablesWithoutRowid) {
        ProcessSqlResult out;
        try {
            Tokenizer tokenizer;
            auto tokens = tokenizer.tokenize(sql);
            Parser parser;
            out.parseResult = parser.parse(std::move(tokens));
        } catch (const TokenizeError& e) {
            out.parseResult.errors.push_back(ParseError{std::string(e.what()), e.location});
            return out;
        }

        // A statement the parser stopped short of is not the input: what it built leaves out the
        // rest, and generated code for it would run a different statement — a DELETE whose WHERE
        // was left behind removes every row. It is reported and generates nothing.
        if (!out.parseResult) {
            return out;
        }

        Validator validator;
        out.validationErrors = validator.validate(*out.parseResult.astNodePointer);
        if (!out.validationErrors.empty()) {
            return out;
        }

        CodeGenerator codeGenerator;
        codeGenerator.codeGenPolicy = policy;
        codeGenerator.context().sourceTableColumnsByNormalizedName = sourceTables;
        codeGenerator.context().sourceTablesWithoutRowid = sourceTablesWithoutRowid;
        out.codegen = codeGenerator.generate(*out.parseResult.astNodePointer);
        return out;
    }

    namespace {

        /** The names of this batch sqlite_orm has no type for, and which of them are views. */
        struct UngeneratableNames {
            std::set<std::string> all;
            std::set<std::string> views;
        };

        /** Name a dropped statement goes by in a warning; empty when the statement creates nothing. */
        std::string createdObjectName(const AstNode& node) {
            if (const auto* createView = dynamic_cast<const CreateViewNode*>(&node)) {
                return stripIdentifierQuotes(createView->viewName);
            }
            if (const auto* createIndex = dynamic_cast<const CreateIndexNode*>(&node)) {
                return stripIdentifierQuotes(createIndex->indexName);
            }
            if (const auto* createTrigger = dynamic_cast<const CreateTriggerNode*>(&node)) {
                return stripIdentifierQuotes(createTrigger->triggerName);
            }
            return {};
        }

        std::string quotedNameList(const std::set<std::string>& names) {
            std::string joined;
            for (const std::string& name: names) {
                if (!joined.empty()) {
                    joined += ", ";
                }
                joined += "`" + name + "`";
            }
            return joined;
        }

        /**
         *  Generates every statement of the batch, dropping the ones that name something this
         *  batch cannot map, and recording in `ungeneratable` whatever generation left out.
         */
        std::vector<CodeGenResult>
        generateBatch(const std::vector<ParseResult>& parseResults,
                      const std::vector<std::vector<ValidationError>>& validationErrors,
                      const CodeGenPolicy* policy,
                      const std::map<std::string, std::vector<SourceTableColumn>>& sourceTables,
                      const std::set<std::string>& sourceTablesWithoutRowid,
                      const std::set<std::string>& schemaObjectNames,
                      const std::set<std::string>& virtualTableNames,
                      UngeneratableNames& ungeneratable) {
            std::vector<CodeGenResult> generated(parseResults.size());
            std::map<std::string, int> batchVariableUses;
            for (size_t index = 0; index < parseResults.size(); ++index) {
                const AstNode* root = parseResults[index].astNodePointer.get();
                if (!parseResults[index] || !validationErrors[index].empty()) {
                    continue;
                }
                CodeGenerator codeGenerator;
                codeGenerator.codeGenPolicy = policy;
                CodeGeneratorContext& context = codeGenerator.context();
                context.sourceTableColumnsByNormalizedName = sourceTables;
                context.sourceTablesWithoutRowid = sourceTablesWithoutRowid;
                context.schemaObjectNames = schemaObjectNames;
                context.virtualTableNames = virtualTableNames;
                context.batchVariableUses = batchVariableUses;
                context.ungeneratableTables = ungeneratable.all;
                context.ungeneratableViews = ungeneratable.views;
                CodeGenResult result = codeGenerator.generate(*root);
                // Whatever this statement could not map outlives it: the batch is one database.
                ungeneratable.all = context.ungeneratableTables;
                ungeneratable.views = context.ungeneratableViews;
                if (!context.referencedUngeneratableTables.empty()) {
                    // The statement turned a name with no C++ type behind it into a struct name,
                    // so it is left out whole rather than emitted with a dangling reference. Its
                    // own output goes with it, including the result variable names it took.
                    const std::string kind(context.referencedUngeneratableKind());
                    const std::string createdName = createdObjectName(*root);
                    if (!createdName.empty()) {
                        generated[index].warnings.push_back("`" + createdName + "` rests on a " + kind +
                                                            " that is not generated and is not merged into "
                                                            "make_storage()");
                        if (dynamic_cast<const CreateViewNode*>(root)) {
                            context.markUngeneratableView(createdName);
                            ungeneratable.all = context.ungeneratableTables;
                            ungeneratable.views = context.ungeneratableViews;
                        }
                    } else {
                        generated[index].warnings.push_back(
                            "a statement naming " + quotedNameList(context.referencedUngeneratableTables) +
                            " rests on a " + kind + " that is not generated and is left out");
                    }
                    continue;
                }
                batchVariableUses = std::move(context.batchVariableUses);
                generated[index] = std::move(result);
            }
            return generated;
        }

    }  // namespace

    std::vector<ProcessSqlResult> processMultiSql(std::string_view sql, const CodeGenPolicy* policy) {
        std::vector<ParseResult> parseResults;
        try {
            Tokenizer tokenizer;
            auto tokens = tokenizer.tokenize(sql);
            Parser parser;
            parseResults = parser.parseAll(std::move(tokens));
        } catch (const TokenizeError& e) {
            ProcessSqlResult one;
            one.parseResult.errors.push_back(ParseError{std::string(e.what()), e.location});
            std::vector<ProcessSqlResult> results;
            results.push_back(std::move(one));
            return results;
        }

        const auto sourceTables = collectSourceTables(parseResults);
        const auto sourceTablesWithoutRowid = collectTablesWithoutRowid(parseResults);
        const auto schemaObjectNames = collectSchemaObjectNames(parseResults);
        const auto virtualTableNames = collectVirtualTableNames(parseResults);
        std::vector<std::vector<ValidationError>> validationErrors(parseResults.size());
        for (size_t index = 0; index < parseResults.size(); ++index) {
            // A statement the parser stopped short of is reported and generates nothing (see
            // processSqlWithSourceTables): what it built is not the input.
            if (!parseResults[index]) {
                continue;
            }
            Validator validator;
            validationErrors[index] = validator.validate(*parseResults[index].astNodePointer);
        }

        // A table or a view this batch cannot map is a name sqlite_orm has no type for, so every
        // statement resting on it has to be left out too — otherwise the snippet names a struct
        // that was never generated. Which names those are is only known once the batch has been
        // generated, and a statement may name a table declared after it (a foreign key, at least,
        // SQLite accepts in either order), so the batch is generated again whenever that set has
        // grown. It only ever grows and is bounded by the number of statements, so this settles;
        // a batch with nothing left out is generated exactly once.
        UngeneratableNames ungeneratable;
        std::vector<CodeGenResult> generated;
        for (;;) {
            const size_t knownBefore = ungeneratable.all.size();
            generated = generateBatch(parseResults,
                                      validationErrors,
                                      policy,
                                      sourceTables,
                                      sourceTablesWithoutRowid,
                                      schemaObjectNames,
                                      virtualTableNames,
                                      ungeneratable);
            if (ungeneratable.all.size() == knownBefore) {
                break;
            }
        }

        std::vector<ProcessSqlResult> results;
        results.reserve(parseResults.size());
        for (size_t index = 0; index < parseResults.size(); ++index) {
            ProcessSqlResult one;
            one.parseResult = std::move(parseResults[index]);
            one.validationErrors = std::move(validationErrors[index]);
            one.codegen = std::move(generated[index]);
            results.push_back(std::move(one));
        }
        return results;
    }

    namespace {

        /**
         *  Post-pass for the `guard` savepoint style: same-name savepoints get unique guard
         *  variables (`sp_savepoint`, `sp_savepoint_2`, …) and RELEASE / ROLLBACK TO resolve
         *  against the innermost open savepoint with that name, following SQLite stack
         *  semantics (both pop the more recent savepoints; ROLLBACK TO keeps the matched one,
         *  COMMIT/ROLLBACK clear the whole stack).
         */
        std::vector<std::string> resolveGuardSavepoints(std::vector<std::string> statements,
                                                        const std::vector<const AstNode*>& statementNodes) {
            struct OpenGuard {
                std::string name;
                std::string variableName;
            };
            std::vector<OpenGuard> stack;
            std::map<std::string, int> usesByBaseVariable;

            auto findInnermost = [&](const std::string& name) -> std::optional<size_t> {
                for (size_t i = stack.size(); i-- > 0;) {
                    if (stack[i].name == name) {
                        return i;
                    }
                }
                return std::nullopt;
            };

            for (size_t index = 0; index < statements.size(); ++index) {
                const AstNode* node = index < statementNodes.size() ? statementNodes[index] : nullptr;
                std::string& code = statements[index];
                if (const auto* savepointNode = dynamic_cast<const SavepointNode*>(node);
                    savepointNode && code.starts_with("auto ") &&
                    code.find("storage.savepoint_guard(") != std::string::npos) {
                    const std::string baseVariable = savepointGuardVariableName(savepointNode->name);
                    const int use = ++usesByBaseVariable[baseVariable];
                    std::string variableName = baseVariable;
                    if (use > 1) {
                        variableName += "_" + std::to_string(use);
                        code.replace(code.find(baseVariable), baseVariable.size(), variableName);
                    }
                    stack.push_back(OpenGuard{savepointNode->name, std::move(variableName)});
                    continue;
                }
                if (const auto* releaseNode = dynamic_cast<const ReleaseNode*>(node);
                    releaseNode && code.ends_with(".release();")) {
                    if (const auto matched = findInnermost(releaseNode->name)) {
                        code = stack[*matched].variableName + ".release();";
                        stack.resize(*matched);  // RELEASE pops the matched savepoint and everything above
                    }
                    continue;
                }
                if (const auto* transactionControl = dynamic_cast<const TransactionControlNode*>(node)) {
                    if (transactionControl->rollbackToSavepoint && code.ends_with(".rollback_to();")) {
                        if (const auto matched = findInnermost(*transactionControl->rollbackToSavepoint)) {
                            code = stack[*matched].variableName + ".rollback_to();";
                            stack.resize(*matched + 1);  // ROLLBACK TO keeps the matched savepoint open
                        }
                    } else if (!transactionControl->rollbackToSavepoint) {
                        stack.clear();  // COMMIT / plain ROLLBACK end the transaction and every savepoint
                    }
                    continue;
                }
            }
            return statements;
        }

        /**
         *  Post-pass for the `functional` savepoint style: statements between
         *  `storage.savepoint(name, [&] { … })` and the matching RELEASE move inside the lambda.
         *  A savepoint whose RELEASE never appears in the batch degrades to the manual call so the
         *  emitted code stays valid.
         *
         *  This is where several statements end up in one block of code, so it is also where the
         *  block is assembled span by span: the statements it wraps keep their own, indented along
         *  with the text they cover, the SAVEPOINT owns the line opening the lambda and the RELEASE
         *  the lines closing it.
         *
         *  `statements`, `statementNodes`, `statementOrigins` and `statementExpressionSpans` are
         *  filled in step by the caller, one entry per statement, so an index into one is an index
         *  into all four.
         */
        std::vector<CodeSpanBuilder>
        foldFunctionalSavepoints(std::vector<std::string> statements,
                                 const std::vector<const AstNode*>& statementNodes,
                                 const std::vector<std::optional<GeneratedFrom>>& statementOrigins,
                                 const std::vector<std::vector<GeneratedCodeSpan>>& statementExpressionSpans) {
            struct OpenWrap {
                std::string name;
                std::string header;
                std::optional<GeneratedFrom> origin;
                std::vector<CodeSpanBuilder> innerStatements;
            };
            std::vector<OpenWrap> stack;
            std::vector<CodeSpanBuilder> out;

            auto appendStatement = [&](CodeSpanBuilder statement) {
                if (!stack.empty()) {
                    stack.back().innerStatements.push_back(std::move(statement));
                } else {
                    out.push_back(std::move(statement));
                }
            };

            for (size_t index = 0; index < statements.size(); ++index) {
                const AstNode* node = statementNodes[index];
                const std::optional<GeneratedFrom>& origin = statementOrigins[index];
                std::string& code = statements[index];
                if (const auto* savepointNode = dynamic_cast<const SavepointNode*>(node);
                    savepointNode && code.find(", [&] {") != std::string::npos) {
                    std::string header = code.substr(0, code.find('\n'));
                    stack.push_back(OpenWrap{savepointNode->name, std::move(header), origin, {}});
                    continue;
                }
                if (const auto* releaseNode = dynamic_cast<const ReleaseNode*>(node);
                    releaseNode && !stack.empty() && stack.back().name == releaseNode->name) {
                    OpenWrap wrap = std::move(stack.back());
                    stack.pop_back();
                    CodeSpanBuilder block;
                    block.appendFragment(wrap.header, wrap.origin);
                    for (const CodeSpanBuilder& inner: wrap.innerStatements) {
                        block.append("\n");
                        block.appendBuilt(inner.indented());
                    }
                    // The RELEASE is what closes the block, so the lines closing the lambda are its
                    // own: a consumer highlighting it lands on them rather than on nothing.
                    block.append("\n    ");
                    block.appendFragment("return true;\n});", origin);
                    appendStatement(std::move(block));
                    continue;
                }
                // A statement whose code ends in a line break of its own (a CREATE VIRTUAL TABLE)
                // keeps it, but as separation rather than as part of what the statement covers.
                const size_t codeEnd = code.find_last_not_of('\n') + 1;
                CodeSpanBuilder statement;
                statement.appendFragment(std::string_view(code).substr(0, codeEnd),
                                         origin,
                                         statementExpressionSpans[index]);
                statement.append(std::string_view(code).substr(codeEnd));
                appendStatement(std::move(statement));
            }

            // Unmatched SAVEPOINTs: unwind to plain manual calls followed by their inner statements.
            while (!stack.empty()) {
                OpenWrap wrap = std::move(stack.back());
                stack.pop_back();
                std::vector<CodeSpanBuilder> unwound;
                const size_t nameStart = wrap.header.find('(');
                const size_t nameEnd = wrap.header.find(", [&] {");
                CodeSpanBuilder manualCall;
                manualCall.appendFragment("storage.savepoint" + wrap.header.substr(nameStart, nameEnd - nameStart) +
                                              ");",
                                          wrap.origin);
                unwound.push_back(std::move(manualCall));
                for (CodeSpanBuilder& inner: wrap.innerStatements) {
                    unwound.push_back(std::move(inner));
                }
                for (CodeSpanBuilder& statement: unwound) {
                    if (!stack.empty()) {
                        stack.back().innerStatements.push_back(std::move(statement));
                    } else {
                        out.push_back(std::move(statement));
                    }
                }
            }
            return out;
        }

    }  // namespace

    std::string joinGeneratedCode(const std::vector<ProcessSqlResult>& results) {
        return joinGeneratedCodeWithSpans(results).code;
    }

    JoinedGeneratedCode joinGeneratedCodeWithSpans(const std::vector<ProcessSqlResult>& results) {
        // Standalone DDL codegen wraps each statement in its own `auto storage = ...`; a batch
        // describes ONE database, so merge every storage argument into a single make_storage().
        static constexpr std::string_view storageMarker = "\nauto storage = make_storage(\"\",\n    ";

        std::vector<PlacedFragment> structBlocks;
        std::vector<PlacedFragment> storageArguments;
        std::vector<PlacedFragment> dependentStorageArguments;
        std::vector<std::string> otherStatements;
        std::vector<const AstNode*> otherStatementNodes;
        std::vector<std::optional<GeneratedFrom>> otherStatementOrigins;
        std::vector<std::vector<GeneratedCodeSpan>> otherStatementExpressionSpans;
        for (size_t index = 0; index < results.size(); ++index) {
            const std::string& code = results[index].codegen.code;
            if (code.empty()) {
                continue;
            }
            const AstNode* root = results[index].parseResult.astNodePointer.get();
            const std::optional<GeneratedFrom> origin =
                root ? std::optional<GeneratedFrom>(generatedFromStatement(index, *root)) : std::nullopt;
            const size_t markerPosition = code.find(storageMarker);
            if (markerPosition != std::string::npos && code.ends_with(");")) {
                std::string structPart = code.substr(0, markerPosition);
                while (!structPart.empty() && structPart.back() == '\n') {
                    structPart.pop_back();
                }
                if (!structPart.empty()) {
                    structBlocks.push_back(PlacedFragment{std::move(structPart), origin});
                }
                storageArguments.push_back(
                    PlacedFragment{code.substr(markerPosition + storageMarker.size(),
                                               code.size() - markerPosition - storageMarker.size() - 2),
                                   origin});
                continue;
            }
            // A virtual table is generated as a struct and a `make_virtual_table` of its own, which
            // stands outside make_storage(); the tables and views the storage maps may still name
            // its struct, so the whole of it goes among the declarations written before the storage.
            if (dynamic_cast<const CreateVirtualTableNode*>(root)) {
                std::string declaration = code;
                while (!declaration.empty() && declaration.back() == '\n') {
                    declaration.pop_back();
                }
                structBlocks.push_back(PlacedFragment{std::move(declaration), origin});
                continue;
            }
            // An index or a trigger is generated as a bare make_storage() argument, whatever the
            // form the generator picked for it, so the statement it came from is what tells them
            // apart from a statement that stands on its own.
            if (dynamic_cast<const CreateIndexNode*>(root) || dynamic_cast<const CreateTriggerNode*>(root)) {
                std::string argument = code;
                while (!argument.empty() &&
                       (argument.back() == '\n' || argument.back() == ';' || argument.back() == ' ')) {
                    argument.pop_back();
                }
                dependentStorageArguments.push_back(PlacedFragment{std::move(argument), origin});
                continue;
            }
            // Only a statement placed whole carries its expression spans along: the ones above are
            // cut apart or trimmed, and are DDL besides, which records none. A SAVEPOINT, a RELEASE
            // and a ROLLBACK TO are rewritten below, but they hold no expression to record a span
            // for either.
            otherStatements.push_back(code);
            otherStatementNodes.push_back(root);
            otherStatementOrigins.push_back(origin);
            otherStatementExpressionSpans.push_back(results[index].codegen.expressionSpans);
        }
        storageArguments = storageArgumentOrder(std::move(storageArguments), std::move(dependentStorageArguments));
        otherStatements = resolveGuardSavepoints(std::move(otherStatements), otherStatementNodes);
        const std::vector<CodeSpanBuilder> statementBlocks = foldFunctionalSavepoints(std::move(otherStatements),
                                                                                      otherStatementNodes,
                                                                                      otherStatementOrigins,
                                                                                      otherStatementExpressionSpans);

        CodeSpanBuilder out;
        for (const PlacedFragment& structBlock: structBlocks) {
            if (!out.empty()) {
                out.append("\n\n");
            }
            out.appendFragment(structBlock.text, structBlock.origin);
        }
        if (!out.empty()) {
            out.append("\n");
        }
        if (!storageArguments.empty()) {
            if (!out.empty()) {
                out.append("\n");
            }
            out.append("auto storage = make_storage(\"\"");
            for (const PlacedFragment& storageArgument: storageArguments) {
                out.append(",\n    ");
                out.appendFragment(storageArgument.text, storageArgument.origin);
            }
            out.append(");\n");
        }
        bool separatorAdded = out.empty();
        for (const CodeSpanBuilder& statement: statementBlocks) {
            if (!separatorAdded) {
                out.append("\n");
                separatorAdded = true;
            }
            out.appendBuilt(statement);
            if (out.code().back() != '\n') {
                out.append("\n");
            }
        }
        return JoinedGeneratedCode{out.takeCode(), out.takeSpans(), out.takeExpressionSpans()};
    }

}  // namespace sqlite2orm
