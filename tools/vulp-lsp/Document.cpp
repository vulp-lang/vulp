#include "Document.hpp"

#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>

#include "lexer/Lexer.hpp"
#include "parser/Parser.hpp"
#include "sema/Semantics.hpp"
#include "sema/Complexity.hpp"

namespace Lsp {
namespace {
    llvm::json::Object json_position(Position position) {
        return llvm::json::Object{{"line", position.line}, {"character", position.character}};
    }

    auto coordinates(Position position) {
        return std::pair{position.line, position.character};
    }

    size_t utf8_width(unsigned char byte) {
        if (byte < 0x80) return 1;
        if (byte < 0xe0) return 2;
        if (byte < 0xf0) return 3;
        return 4;
    }
}

bool Range::contains(Position pos) const {
    return coordinates(start) <= coordinates(pos) && coordinates(pos) < coordinates(end);
}

bool Range::overlaps(const Range& other) const {
    if (start == end) return other.contains(start) || start == other.end;
    if (other.start == other.end) return contains(other.start) || other.start == end;
    return coordinates(start) < coordinates(other.end) && coordinates(other.start) < coordinates(end);
}

llvm::json::Object Range::json() const {
    return llvm::json::Object{{"start", json_position(start)}, {"end", json_position(end)}};
}

Document::Document(const std::string& uri, int64_t version, std::string source)
    : version_(version), source_(std::move(source)) {
    // Preserve the source bytes. Vulp and LSP disagree on bare carriage returns.
    size_t extra_bytes = 0;
    for (size_t i = 0; i < source_.size();) {
        const auto width = utf8_width(source_[i]);
        if (source_[i] == '\n') {
            compiler_lines_.push_back(i + 1);
            editor_lines_.push_back(i + 1);
        } else if (source_[i] == '\r' && (i + 1 == source_.size() || source_[i + 1] != '\n')) {
            editor_lines_.push_back(i + 1);
        } else if (width > 1) {
            extra_bytes += width - (width == 4 ? 2 : 1);
            utf16_checkpoints_.push_back({i + width, extra_bytes});
        }
        i += width;
    }
    index(uri);
}

size_t Document::byte_offset(SourceLoc loc) const {
    const auto line = std::min<size_t>(std::max(1, loc.line) - 1, compiler_lines_.size() - 1);
    const auto begin = compiler_lines_[line];
    auto end = line + 1 < compiler_lines_.size() ? compiler_lines_[line + 1] - 1 : source_.size();
    if (line + 1 < compiler_lines_.size() && end > begin && source_[end - 1] == '\r') --end;
    return std::min(end, begin + std::max(1, loc.col) - 1);
}

Position Document::position_at(size_t offset) const {
    const auto next_line = std::ranges::upper_bound(editor_lines_, offset);
    const auto begin = *std::prev(next_line);
    while (offset > begin && offset < source_.size() && (source_[offset] & 0xc0) == 0x80) --offset;
    const auto utf16_offset = [this](size_t byte) {
        const auto next = std::ranges::upper_bound(utf16_checkpoints_, byte, {}, &Utf16Checkpoint::offset);
        return byte - (next == utf16_checkpoints_.begin() ? 0 : std::prev(next)->extra_bytes);
    };
    return {static_cast<int64_t>(next_line - editor_lines_.begin() - 1),
        static_cast<int64_t>(utf16_offset(offset) - utf16_offset(begin))};
}

Position Document::position(SourceLoc loc) const {
    return position_at(byte_offset(loc));
}

Range Document::name_range(SourceLoc loc, size_t length) const {
    return {position(loc), position({loc.line, loc.col + static_cast<int>(length)})};
}

Range Document::one_character(SourceLoc loc) const {
    auto offset = byte_offset(loc);
    while (offset > 0 && offset < source_.size() && (source_[offset] & 0xc0) == 0x80) --offset;
    const auto start = position_at(offset);
    if (offset == source_.size() || source_[offset] == '\n' || source_[offset] == '\r') {
        return {start, start};
    }
    return {start, position_at(offset + utf8_width(source_[offset]))};
}

const Binding* Document::binding_at(Position pos) const {
    const auto after = std::upper_bound(bindings_.begin(), bindings_.end(), pos,
        [](Position p, const Binding& b) { return coordinates(p) < coordinates(b.use.start); });
    if (after == bindings_.begin()) return nullptr;
    const auto& candidate = *std::prev(after);
    return candidate.use.contains(pos) ? &candidate : nullptr;
}

llvm::json::Array Document::symbols(const std::string& uri, bool hierarchical) const {
    llvm::json::Array result;
    for (const auto& symbol : symbols_) {
        if (!hierarchical) {
            result.push_back(llvm::json::Object{{"name", symbol.name}, {"kind", symbol.kind},
                {"location", llvm::json::Object{{"uri", uri}, {"range", symbol.range.json()}}}});
            continue;
        }
        const auto entry = [](const Symbol& item) {
            return llvm::json::Object{{"name", item.name}, {"kind", item.kind}, {"detail", item.detail},
                {"range", item.range.json()}, {"selectionRange", item.selection.json()}};
        };
        auto object = entry(symbol);
        if (!symbol.children.empty()) {
            llvm::json::Array children;
            for (const auto& child : symbol.children) children.push_back(entry(child));
            object["children"] = std::move(children);
        }
        result.push_back(std::move(object));
    }
    return result;
}

llvm::json::Array Document::diagnostics() const {
    return diagnostics_;
}

struct Document::Indexer {
    Document& document;
    const Sema::ProgramInfo& info;

    void bind(SourceLoc use, SourceLoc definition, const std::string& name, std::string description) {
        document.bindings_.push_back({document.name_range(use, name.size()),
            document.name_range(definition, name.size()), std::move(description),
            document.byte_offset(use), document.byte_offset(definition)});
    }

    static std::string variable_label(const Sema::VarInfo& var) {
        return var.type->str() + (var.is_ref ? "& " : " ") + var.name;
    }

    void variable(SourceLoc use, const Sema::VarInfo* var) {
        if (var && var->type) bind(use, var->loc, var->name, variable_label(*var));
    }

    void visible(const Sema::VarInfo* var, SourceLoc begin, size_t end, size_t depth) {
        if (var && var->type) {
            const auto type = var->type->str();
            document.names_.push_back({{var->name, 6, variable_label(*var)},
                document.byte_offset(begin), end, depth, type});
            if (!document.variable_members_.contains(type)) {
                document.variable_members_.emplace(type, member_types(*var->type, true));
            }
        }
    }

    static Signature signature(std::string prefix, std::vector<std::string> params, std::string suffix = {}) {
        prefix += "(";
        for (size_t i = 0; i < params.size(); ++i) {
            if (i != 0) prefix += ", ";
            prefix += params[i];
        }
        return {prefix + ")" + suffix, std::move(params)};
    }

    static Signature function_signature(const Sema::FnInfo& fn) {
        std::vector<std::string> params;
        for (const auto* param : fn.params) params.push_back(variable_label(*param));
        return signature((fn.is_dp ? "dp fn " : "fn ") + fn.name, std::move(params),
            fn.decl->ret ? " -> " + fn.ret->str() : "");
    }

    void function(SourceLoc use, const Sema::FnInfo* fn) {
        if (fn) bind(use, fn->decl->name_loc, fn->name, function_signature(*fn).label);
    }

    static Members member_types(const Sema::Type& type, bool mutable_place) {
        Members members;
        const auto add = [&](std::string name, std::vector<std::string> params, std::string suffix = {}) {
            auto sig = signature("." + name, std::move(params), std::move(suffix));
            members.items.push_back({name, 2, sig.label});
            members.signatures.emplace(std::move(name), std::move(sig));
        };

        if (type.st) {
            for (const auto& field : type.st->fields) {
                members.items.push_back({field.name, 5, field.type->str()});
            }
        }
        const bool sequence = type.is_sequence();
        const bool map = type.kind == Sema::TypeKind::Map;
        const bool growable = type.kind == Sema::TypeKind::Vec || type.kind == Sema::TypeKind::String;
        const bool heap = type.kind == Sema::TypeKind::PQ;
        if (sequence || map || heap) add("len", {}, " -> i64");
        if (heap) {
            const auto* value = type.val ? type.val : type.key;
            add("empty", {}, " -> bool");
            add("top", {}, " -> " + value->str());
            add("priority", {}, " -> " + type.key->str());
            if (mutable_place) {
                std::vector<std::string> params{type.key->str() + " priority"};
                if (type.val) params.push_back(value->str() + " value");
                add("push", std::move(params));
                add("pop", {}, " -> " + value->str());
            }
        }
        if (sequence) {
            const auto* element = type.element();
            add("back", {}, " -> " + element->str());
            const bool sortable = (element->is_numeric() && element->bits <= 128) ||
                element->kind == Sema::TypeKind::Bool || element->kind == Sema::TypeKind::String;
            if (mutable_place && sortable) add("sort", {});
        }
        if (growable && mutable_place) {
            add("push", {type.element()->str() + " value"});
            add("pop", {}, " -> " + type.element()->str());
        }
        if (map) {
            add("has", {type.key->str() + " key"}, " -> bool");
            if (mutable_place) add("erase", {type.key->str() + " key"});
        }
        if ((growable || map) && mutable_place) add("clear", {});
        return members;
    }

    void members(const AST::Expr& base, SourceLoc dot) {
        if (base.type && !base.type->is_error()) {
            document.members_[document.byte_offset(dot)] = member_types(*base.type, SemanticAnalyzer::is_place(base));
        }
    }

    void structure(SourceLoc use, const Sema::StructInfo* st) {
        if (st) bind(use, st->decl->name_loc, st->name, "struct " + st->name);
    }

    void field(const Sema::StructField& field, SourceLoc use) {
        bind(use, field.loc, field.name, field.type->str() + " " + field.name);
    }

    void type(const AST::TypeSpec& type) {
        const auto& structs = info.structs;
        if (type.kind == AST::TypeSpec::Kind::Named) {
            const auto match = std::ranges::find(structs, type.name, &Sema::StructInfo::name);
            if (match != structs.end()) structure(type.loc, match->get());
        }
        for (const auto& arg : type.args) this->type(arg);
        expressions(type.dims);
    }

    void expressions(const std::vector<AST::ExprPtr>& list) {
        for (const auto& expr : list) expression(expr);
    }

    void expression(const AST::ExprPtr& node) {
        if (!node) return;
        std::visit(overloaded{
            [&](const AST::NameExpr& e) { variable(node->loc, e.var); },
            [&](const AST::CallExpr& e) {
                function(e.callee_loc, e.fn);
                structure(e.callee_loc, e.st);
                expressions(e.args);
            },
            [&](const AST::ArrayLit& e) { expressions(e.elems); },
            [&](const AST::RangeLit& e) { expression(e.lo); expression(e.hi); },
            [&](const AST::UnaryExpr& e) { expression(e.operand); },
            [&](const AST::BinaryExpr& e) { expression(e.lhs); expression(e.rhs); },
            [&](const AST::AssignExpr& e) { expression(e.target); expression(e.value); },
            [&](const AST::IncDecExpr& e) { expression(e.target); },
            [&](const AST::CastExpr& e) { type(e.target); expression(e.operand); },
            [&](const AST::IndexExpr& e) { expression(e.base); expression(e.index); },
            [&](const AST::FieldExpr& e) {
                members(*e.base, e.dot_loc);
                if (e.field_index >= 0 && e.base->type && e.base->type->st) {
                    const auto& fields = e.base->type->st->fields;
                    field(fields[e.field_index], node->loc);
                }
                expression(e.base);
            },
            [&](const AST::MethodCallExpr& e) {
                members(*e.base, e.dot_loc);
                expression(e.base);
                expressions(e.args);
            },
            [](const auto&) {}
        }, node->node);
    }

    size_t scope_end(const AST::Stmt& stmt) const {
        if (const auto* block = std::get_if<AST::BlockStmt>(&stmt.node); block && !block->closed) {
            return document.source_.size() + 1;
        }
        return document.byte_offset(stmt.end_loc);
    }

    void scoped(const AST::StmtPtr& stmt, size_t depth) {
        if (stmt) statement(stmt, scope_end(*stmt), depth + 1);
    }

    void statement(const AST::StmtPtr& node, size_t end, size_t depth) {
        if (!node) return;
        std::visit(overloaded{
            [&](const AST::ExprStmt& s) { expression(s.expr); },
            [&](const AST::BlockStmt& s) {
                for (const auto& stmt : s.stmts) statement(stmt, scope_end(*node), depth + 1);
            },
            [&](const AST::VarDeclStmt& s) {
                type(s.type);
                for (const auto& decl : s.decls) {
                    variable(decl.loc, decl.var);
                    visible(decl.var, decl.end_loc, end, depth);
                    expression(decl.init);
                }
            },
            [&](const AST::ReadStmt& s) { expressions(s.targets); },
            [&](const AST::PrintStmt& s) { expressions(s.args); },
            [&](const AST::IfStmt& s) {
                expression(s.cond);
                scoped(s.then_branch, depth);
                scoped(s.else_branch, depth);
            },
            [&](const AST::WhileStmt& s) { expression(s.cond); scoped(s.body, depth); },
            [&](const AST::ForInStmt& s) {
                variable(s.var_loc, s.var);
                visible(s.var, s.body->loc, scope_end(*s.body), depth + 1);
                expression(s.iterable);
                scoped(s.body, depth + 1);
            },
            [&](const AST::ForCStmt& s) {
                statement(s.init, scope_end(*s.body), depth + 1);
                expression(s.cond);
                expression(s.step);
                scoped(s.body, depth + 1);
            },
            [&](const AST::TCStmt& s) { scoped(s.body, depth); },
            [&](const AST::ReturnStmt& s) { expression(s.value); },
            [&](const AST::FnDecl& s) {
                function(s.name_loc, s.info);
                for (const auto& param : s.params) {
                    type(param.type);
                    variable(param.loc, param.var);
                    visible(param.var, s.body->loc, scope_end(*s.body), depth + 1);
                }
                if (s.ret) type(*s.ret);
                scoped(s.body, depth);
            },
            [&](const AST::StructDecl& s) {
                structure(s.name_loc, s.info);
                for (const auto& decl : s.fields) type(decl.type);
                if (s.info) for (const auto& entry : s.info->fields) field(entry, entry.loc);
            },
            [](const auto&) {}
        }, node->node);
    }

    Symbol symbol(const std::string& name, int kind, SourceLoc name_loc, Range range, std::string detail = {}) {
        return {name, kind, range, document.name_range(name_loc, name.size()), std::move(detail), {}};
    }

    void outline_and_callables(const AST::Stmt& stmt) {
        const auto body_range = [&](SourceLoc name, size_t length) {
            return stmt.end_loc.line > 0
                ? Range{document.position(stmt.loc), document.position(stmt.end_loc)}
                : document.name_range(name, length);
        };
        const auto end = document.source_.size() + 1;
        if (auto fn = std::get_if<AST::FnDecl>(&stmt.node)) {
            const auto sig = fn->info ? function_signature(*fn->info) : Signature{};
            document.symbols_.push_back(symbol(fn->name, 12, fn->name_loc,
                body_range(fn->name_loc, fn->name.size()), sig.label));
            if (fn->info) {
                document.names_.push_back({{fn->name, 3, sig.label}, 0, end, 0, {}});
                document.signatures_[fn->name] = {sig};
            }
        } else if (auto st = std::get_if<AST::StructDecl>(&stmt.node)) {
            auto entry = symbol(st->name, 23, st->name_loc, body_range(st->name_loc, st->name.size()));
            std::vector<std::string> fields;
            for (size_t i = 0; i < st->fields.size(); ++i) {
                const auto& field = st->fields[i];
                const auto range = document.name_range(field.loc, field.name.size());
                const auto detail = st->info ? st->info->fields[i].type->str() : AST::print_type_spec(field.type);
                entry.children.push_back(symbol(field.name, 8, field.loc, range, detail));
                fields.push_back(detail + " " + field.name);
            }
            document.symbols_.push_back(std::move(entry));
            if (st->info) {
                document.names_.push_back({{st->name, 22, "struct " + st->name}, 0, end, 0, {}});
                auto& signatures = document.signatures_[st->name];
                signatures.push_back(signature(st->name, {}, " -> " + st->name));
                if (!fields.empty()) signatures.push_back(signature(st->name, std::move(fields), " -> " + st->name));
            }
        } else if (auto vars = std::get_if<AST::VarDeclStmt>(&stmt.node)) {
            for (const auto& var : vars->decls) {
                const auto span = document.name_range(var.loc, var.name.size());
                document.symbols_.push_back(symbol(var.name, 13, var.loc, span,
                    var.var ? var.var->type->str() : ""));
            }
        }
    }
};

void Document::index(const std::string& uri) {
    Diagnostics diagnostics(uri, source_);
    tokens_ = Lexer::tokenize(source_, diagnostics);
    const auto lex_errors = diagnostics.count();
    Parser parser(tokens_, diagnostics, true);
    parser.parse();
    const auto syntax_errors = diagnostics.count();
    auto program = parser.take_program();

    // Editor recovery keeps completed statements available for navigation and completion.
    // Publish the first failing stage, as the normal compiler does.
    Sema::TypeContext types;
    SemanticAnalyzer sema(program, diagnostics, types);
    sema.analyze();
    if (!diagnostics.has_errors()) ComplexityAnalyzer(program, diagnostics).analyze();
    Indexer indexer{*this, sema.program_info()};
    signatures_ = builtin_signatures();
    for (const auto& item : program.items) {
        indexer.outline_and_callables(*item);
        indexer.statement(item, source_.size() + 1, 0);
    }
    std::ranges::sort(bindings_, {}, &Binding::use_offset);
    const auto duplicate = std::ranges::unique(bindings_, [](const Binding& left, const Binding& right) {
        return left.use_offset == right.use_offset && left.definition_offset == right.definition_offset;
    });
    bindings_.erase(duplicate.begin(), duplicate.end());

    const auto visible_errors = lex_errors ? lex_errors : syntax_errors ? syntax_errors : diagnostics.count();
    for (size_t i = 0; i < visible_errors; ++i) {
        const auto& error = diagnostics.all()[i];
        const auto token = std::lower_bound(tokens_.begin(), tokens_.end(), error.loc, [](const Token& t, SourceLoc p) {
            return std::tie(t.line, t.column) < std::tie(p.line, p.col);
        });
        auto range = token != tokens_.end() && token->line == error.loc.line &&
                           token->column == error.loc.col && token->end_column >= token->column
            ? Range{position(error.loc), position({token->line, token->end_column})}
            : one_character(error.loc);
        if (error.missing_semicolon) {
            const auto insert = position(*error.missing_semicolon);
            range = {insert, insert};
            semicolon_fixes_.push_back({insert, range, i});
        }
        diagnostics_.push_back(llvm::json::Object{{"range", range.json()}, {"severity", error.severity},
            {"source", "vulp"}, {"code", error.stage}, {"message", llvm::json::fixUTF8(error.message)}});
    }
}
}
