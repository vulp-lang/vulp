#include "Document.hpp"

#include <algorithm>
#include <iterator>

#include <llvm/Support/Error.h>

#include "lexer/Lexer.hpp"

namespace Lsp {
namespace {
using llvm::json::Array;
using llvm::json::Object;
using llvm::json::Value;

bool identifier_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

Object location(const std::string& uri, Range range) {
    return Object{{"uri", uri}, {"range", range.json()}};
}

Object edit(Range range, std::string_view text) {
    return Object{{"range", range.json()}, {"newText", std::string(text)}};
}

Object workspace_edit(const std::string& uri, int64_t version, bool versioned, Array edits) {
    if (versioned) {
        return Object{{"documentChanges", Array{Object{{"textDocument", Object{{"uri", uri}, {"version", version}}},
            {"edits", std::move(edits)}}}}};
    }
    return Object{{"changes", Object{{uri, std::move(edits)}}}};
}

// Vulp identifiers are ASCII, so their UTF-16 width is also their source byte length.
size_t binding_length(const Binding& binding) {
    return static_cast<size_t>(binding.use.end.character - binding.use.start.character);
}

bool macro_keyword(TokenType type) {
    return type == TokenType::PRINT || type == TokenType::PRINTLN || type == TokenType::READ;
}
}

std::optional<size_t> Document::offset_at(Position pos) const {
    if (pos.line < 0 || pos.character < 0 || static_cast<uint64_t>(pos.line) >= editor_lines_.size()) {
        return std::nullopt;
    }
    const auto line = static_cast<size_t>(pos.line);
    const auto begin = editor_lines_[line];
    auto end = line + 1 < editor_lines_.size() ? editor_lines_[line + 1] - 1 : source_.size();
    if (end > begin && end < source_.size() && source_[end] == '\n' && source_[end - 1] == '\r') --end;
    int64_t column = 0;
    for (size_t byte = begin; byte < end;) {
        if (column == pos.character) return byte;
        const auto lead = static_cast<unsigned char>(source_[byte]);
        const size_t width = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        byte += width;
        column += width == 4 ? 2 : 1;
        if (column > pos.character) return std::nullopt;
    }
    return end; // LSP clamps positions past the end of a line.
}

bool Document::in_code(size_t offset) const {
    char quote = '\0';
    const auto begin = *std::prev(std::ranges::upper_bound(compiler_lines_, offset));
    for (size_t i = begin; i < offset; ++i) {
        const char c = source_[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = '\0';
        } else if (c == '#') {
            return false;
        } else if (c == '"' || c == '\'') {
            quote = c;
        }
    }
    return !quote;
}

Array Document::references(const std::string& uri, const Binding& binding, bool include_declaration) const {
    Array result;
    for (const auto& entry : bindings_) {
        if (entry.definition_offset == binding.definition_offset &&
            (include_declaration || entry.use_offset != entry.definition_offset)) {
            result.push_back(location(uri, entry.use));
        }
    }
    return result;
}

Value Document::prepare_rename(const Binding& binding) const {
    return Object{{"range", binding.use.json()},
        {"placeholder", source_.substr(binding.use_offset, binding_length(binding))}};
}

llvm::Expected<Object> Document::rename(const std::string& uri, const Binding& binding,
                                       std::string_view name, bool versioned) const {
    const auto invalid = [](const char* message) {
        return llvm::createStringError(llvm::inconvertibleErrorCode(), message);
    };
    if (!can_rename()) return invalid("Fix the document's errors before renaming a symbol");
    const auto length = binding_length(binding);
    const std::string replacement(name);
    Diagnostics spelling("", replacement);
    const auto tokens = Lexer::tokenize(replacement, spelling);
    if (spelling.has_errors() || tokens.size() != 2 || tokens.front().type != TokenType::IDENTIFIER ||
        tokens.front().lexeme != name) {
        return invalid("The new name must be a Vulp identifier");
    }
    if (source_.compare(binding.use_offset, length, name) == 0) {
        return workspace_edit(uri, version_, versioned, {});
    }

    Array edits;
    std::vector<size_t> edit_offsets;
    for (const auto& entry : bindings_) {
        if (entry.definition_offset == binding.definition_offset) {
            edit_offsets.push_back(entry.use_offset);
            edits.push_back(edit(entry.use, name));
        }
    }
    // Keep the resulting buffer within the same size bound as the server's input.
    constexpr size_t max_source = 16 * 1024 * 1024;
    if (name.size() > length && (name.size() - length) > (max_source - source_.size()) / edit_offsets.size()) {
        return invalid("The renamed document is too large");
    }
    std::string changed = source_;
    for (auto offset = edit_offsets.rbegin(); offset != edit_offsets.rend(); ++offset) {
        changed.replace(*offset, length, replacement);
    }

    const Document updated(uri, version_, std::move(changed));
    const auto translated = [&](size_t offset) {
        const auto preceding = std::ranges::lower_bound(edit_offsets, offset) - edit_offsets.begin();
        const auto delta = static_cast<int64_t>(name.size()) - static_cast<int64_t>(length);
        return static_cast<size_t>(static_cast<int64_t>(offset) + preceding * delta);
    };

    // Check every binding, including untouched uses that could be captured by the new name.
    if (!updated.can_rename() || bindings_.size() != updated.bindings_.size()) {
        return invalid("The new name conflicts with another declaration or would make the program invalid");
    }
    for (size_t i = 0; i < bindings_.size(); ++i) {
        if (translated(bindings_[i].use_offset) != updated.bindings_[i].use_offset ||
            translated(bindings_[i].definition_offset) != updated.bindings_[i].definition_offset) {
            return invalid("The new name would change which declaration a reference points to");
        }
    }
    return workspace_edit(uri, version_, versioned, std::move(edits));
}

Array Document::code_actions(const std::string& uri, Range range, bool versioned) const {
    Array result;
    for (const auto& fix : semicolon_fixes_) {
        if (!range.overlaps(fix.diagnostic_range)) continue;
        auto changes = workspace_edit(uri, version_, versioned, Array{edit({fix.insert, fix.insert}, ";")});
        result.push_back(Object{{"title", "Insert missing ';'"}, {"kind", "quickfix"}, {"isPreferred", true},
            {"diagnostics", Array{diagnostics_[fix.diagnostic_index]}}, {"edit", std::move(changes)}});
    }
    return result;
}

Array Document::completion(Position pos) const {
    const auto offset = offset_at(pos);
    if (!offset || !in_code(*offset)) return {};
    auto begin = *offset;
    auto end = *offset;
    while (begin && identifier_char(source_[begin - 1])) --begin;
    while (end < source_.size() && identifier_char(source_[end])) ++end;
    const std::string_view prefix(source_.data() + begin, *offset - begin);
    const Range replace{position_at(begin), position_at(end)};
    Array result;
    const auto add = [&](const Completion& candidate) {
        if (candidate.name.starts_with(prefix)) {
            result.push_back(Object{{"label", candidate.name}, {"kind", candidate.kind},
                {"detail", candidate.detail}, {"textEdit", edit(replace, candidate.name)}});
        }
    };

    const auto next = std::ranges::lower_bound(tokens_, begin, {}, [this](const Token& token) {
        return byte_offset(token.loc());
    });
    if (next != tokens_.begin() && std::prev(next)->type == TokenType::DOT) {
        if (const auto* member = members(*std::prev(next))) {
            for (const auto& item : member->items) add(item);
        }
        return result;
    }

    std::map<std::string_view, const VisibleName*> visible;
    for (const auto& name : names_) {
        if (name.begin <= *offset && *offset < name.end && name.item.name.starts_with(prefix)) {
            auto [entry, inserted] = visible.try_emplace(name.item.name, &name);
            if (!inserted && name.depth >= entry->second->depth) entry->second = &name;
        }
    }
    for (const auto& [name, candidate] : visible) add(candidate->item);
    for (const auto& [name, token] : Lexer::keywords()) {
        add({name, is_type_keyword(token) ? 25 : 14, {}});
    }
    if (!visible.contains("dp")) add({"dp", 14, "Memoized function modifier"});
    for (const auto width : {8, 16, 32, 64, 128, 256}) {
        for (const auto* sign : {"i", "u"}) add({sign + std::to_string(width), 25, {}});
    }
    for (const auto* builtin : {"min", "max", "abs", "exit", "gcd", "lcm", "isqrt", "modpow"}) {
        if (!visible.contains(builtin)) add({builtin, 3, signatures_.at(builtin).front().label});
    }
    return result;
}

const Document::Members* Document::members(const Token& dot) const {
    const auto offset = byte_offset(dot.loc());
    if (const auto exact = members_.find(offset); exact != members_.end()) return &exact->second;

    // A malformed enclosing statement may have been dropped by the parser.
    // A plain receiver can still be resolved in the recovered lexical scope.
    const auto index = &dot - tokens_.data();
    if (index <= 0 || tokens_[index - 1].type != TokenType::IDENTIFIER ||
        (index > 1 && tokens_[index - 2].type == TokenType::DOT)) return nullptr;
    const auto& name = tokens_[index - 1].lexeme;
    const VisibleName* nearest = nullptr;
    for (const auto& candidate : names_) {
        if (candidate.item.name == name && !candidate.member_type.empty() &&
            candidate.begin <= offset && offset < candidate.end &&
            (!nearest || candidate.depth >= nearest->depth)) {
            nearest = &candidate;
        }
    }
    if (!nearest) return nullptr;
    const auto found = variable_members_.find(nearest->member_type);
    return found == variable_members_.end() ? nullptr : &found->second;
}

std::map<std::string, std::vector<Document::Signature>, std::less<>> Document::builtin_signatures() {
    return {
        {"min", {{"min(number a, number b, number ...)", {"number a", "number b", "number ..."}}}},
        {"max", {{"max(number a, number b, number ...)", {"number a", "number b", "number ..."}}}},
        {"gcd", {{"gcd(integer a, integer b)", {"integer a", "integer b"}}}},
        {"lcm", {{"lcm(integer a, integer b)", {"integer a", "integer b"}}}},
        {"isqrt", {{"isqrt(integer n)", {"integer n"}}}},
        {"modpow", {{"modpow(integer base, integer exponent, integer modulus)", {"integer base", "integer exponent", "integer modulus"}}}},
        {"abs", {{"abs(number value)", {"number value"}}}},
        {"exit", {{"exit(i32 code)", {"i32 code"}}}},
        {"print", {{"print(value ...)", {"value ..."}}}},
        {"println", {{"println(value ...)", {"value ..."}}}},
        {"read", {{"read(target, ...)", {"target", "..."}}}},
    };
}

std::vector<Document::Signature> Document::signatures(const Token& callee, const Token* dot) const {
    if (dot) {
        const auto* member = members(*dot);
        if (!member) return {};
        const auto signature = member->signatures.find(callee.lexeme);
        if (signature == member->signatures.end()) return {};
        return {signature->second};
    }
    if (const auto signature = signatures_.find(callee.lexeme); signature != signatures_.end()) {
        return signature->second;
    }
    if (is_type_keyword(callee.type) && callee.type != TokenType::VEC && callee.type != TokenType::MAP &&
        callee.type != TokenType::PQ) {
        return {{callee.lexeme + "(value)", {"value"}}};
    }
    return {};
}

Value Document::signature_help(Position pos) const {
    const auto offset = offset_at(pos);
    if (!offset) return nullptr;
    struct Frame {
        TokenType closer;
        size_t callee;
        size_t argument = 0;
    };
    std::vector<Frame> stack;
    for (size_t i = 0; i < tokens_.size() && byte_offset(tokens_[i].loc()) < *offset; ++i) {
        const auto token = tokens_[i].type;
        switch (token) {
            case TokenType::LEFT_PAREN: {
                const auto previous = i ? tokens_[i - 1].type : TokenType::END_OF_FILE;
                const bool declaration = i > 1 && tokens_[i - 2].type == TokenType::FN;
                const bool call = previous == TokenType::IDENTIFIER || macro_keyword(previous) ||
                    is_type_keyword(previous);
                stack.push_back({TokenType::RIGHT_PAREN, call && !declaration ? i - 1 : tokens_.size()});
                break;
            }
            case TokenType::LEFT_SQUARE_BRACKET:
                stack.push_back({TokenType::RIGHT_SQUARE_BRACKET, tokens_.size()});
                break;
            case TokenType::LEFT_CURLY_BRACKET:
                stack.push_back({TokenType::RIGHT_CURLY_BRACKET, tokens_.size()});
                break;
            case TokenType::RIGHT_PAREN:
            case TokenType::RIGHT_SQUARE_BRACKET:
            case TokenType::RIGHT_CURLY_BRACKET:
                while (!stack.empty() && stack.back().closer != token) stack.pop_back();
                if (!stack.empty()) stack.pop_back();
                break;
            case TokenType::COMMA:
                if (!stack.empty() && stack.back().callee < tokens_.size()) ++stack.back().argument;
                break;
            case TokenType::SEMICOLON:
                while (!stack.empty() && stack.back().closer != TokenType::RIGHT_CURLY_BRACKET) stack.pop_back();
                break;
            default:
                break;
        }
    }
    for (auto frame = stack.rbegin(); frame != stack.rend(); ++frame) {
        if (frame->closer == TokenType::RIGHT_CURLY_BRACKET) break;
        if (frame->callee == tokens_.size()) continue;
        const auto* dot = frame->callee && tokens_[frame->callee - 1].type == TokenType::DOT
            ? &tokens_[frame->callee - 1] : nullptr;
        const auto options = signatures(tokens_[frame->callee], dot);
        if (options.empty()) return nullptr;
        size_t active = 0;
        const bool has_argument = frame->callee + 2 < tokens_.size() &&
            byte_offset(tokens_[frame->callee + 2].loc()) < *offset;
        if (options.size() > 1 && (has_argument || frame->argument)) active = 1;
        Array items;
        for (const auto& option : options) {
            Array params;
            for (const auto& label : option.params) params.push_back(Object{{"label", label}});
            items.push_back(Object{{"label", option.label}, {"parameters", std::move(params)}});
        }
        Object result{{"signatures", std::move(items)}, {"activeSignature", static_cast<int64_t>(active)}};
        if (const auto count = options[active].params.size()) {
            result["activeParameter"] = static_cast<int64_t>(std::min(frame->argument, count - 1));
        }
        return result;
    }
    return nullptr;
}
}
