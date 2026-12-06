#ifndef VULP_LSP_DOCUMENT_HPP
#define VULP_LSP_DOCUMENT_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <llvm/Support/JSON.h>

#include "misc/Diagnostics.hpp"
#include "lexer/Token.hpp"

namespace Lsp {
    struct Position {
        int64_t line;
        int64_t character;
        bool operator==(const Position&) const = default;
    };

    struct Range {
        Position start;
        Position end;

        [[nodiscard]] bool contains(Position pos) const;
        [[nodiscard]] bool overlaps(const Range& other) const;
        [[nodiscard]] llvm::json::Object json() const;
    };

    struct Binding {
        Range use;
        Range definition;
        std::string description;
        size_t use_offset;
        size_t definition_offset;
    };

    // Constructed from one version of a buffer. All results are in LSP coordinates.
    class Document {
    public:
        Document(const std::string& uri, int64_t version, std::string source);
        [[nodiscard]] const Binding* binding_at(Position pos) const;
        [[nodiscard]] llvm::json::Array symbols(const std::string& uri, bool hierarchical) const;
        [[nodiscard]] llvm::json::Array diagnostics() const;
        [[nodiscard]] int64_t version() const { return version_; }
        [[nodiscard]] bool can_rename() const { return diagnostics_.empty(); }
        [[nodiscard]] llvm::json::Array references(const std::string& uri, const Binding& binding,
                                                   bool include_declaration) const;
        [[nodiscard]] llvm::json::Array completion(Position pos) const;
        [[nodiscard]] llvm::json::Value signature_help(Position pos) const;
        [[nodiscard]] llvm::json::Array code_actions(const std::string& uri, Range range, bool versioned) const;
        [[nodiscard]] llvm::json::Value prepare_rename(const Binding& binding) const;
        [[nodiscard]] llvm::Expected<llvm::json::Object> rename(const std::string& uri, const Binding& binding,
                                                              std::string_view name, bool versioned) const;

    private:
        struct Symbol {
            std::string name;
            int kind;
            Range range;
            Range selection;
            std::string detail;
            std::vector<Symbol> children;
        };

        struct Signature {
            std::string label;
            std::vector<std::string> params;
        };

        struct Completion {
            std::string name;
            int kind;
            std::string detail;
        };

        struct VisibleName {
            Completion item;
            size_t begin;
            size_t end;
            size_t depth;
            std::string member_type;
        };

        struct Members {
            std::vector<Completion> items;
            std::map<std::string, Signature, std::less<>> signatures;
        };

        struct SemicolonFix {
            Position insert;
            Range diagnostic_range;
            size_t diagnostic_index;
        };

        struct Utf16Checkpoint {
            size_t offset;
            size_t extra_bytes;
        };

        int64_t version_;
        std::string source_;
        std::vector<size_t> compiler_lines_{0};
        std::vector<size_t> editor_lines_{0};
        std::vector<Utf16Checkpoint> utf16_checkpoints_;
        std::vector<Binding> bindings_;
        std::vector<Symbol> symbols_;
        llvm::json::Array diagnostics_;
        std::vector<SemicolonFix> semicolon_fixes_;
        std::vector<Token> tokens_;
        std::vector<VisibleName> names_;
        std::map<size_t, Members> members_;
        std::map<std::string, Members, std::less<>> variable_members_;
        std::map<std::string, std::vector<Signature>, std::less<>> signatures_;

        [[nodiscard]] size_t byte_offset(SourceLoc loc) const;
        [[nodiscard]] std::optional<size_t> offset_at(Position pos) const;
        [[nodiscard]] Position position_at(size_t offset) const;
        [[nodiscard]] Position position(SourceLoc loc) const;
        [[nodiscard]] Range name_range(SourceLoc loc, size_t length) const;
        [[nodiscard]] Range one_character(SourceLoc loc) const;
        void index(const std::string& uri);
        [[nodiscard]] std::vector<Signature> signatures(const Token& callee, const Token* dot) const;
        [[nodiscard]] const Members* members(const Token& dot) const;
        [[nodiscard]] static std::map<std::string, std::vector<Signature>, std::less<>> builtin_signatures();
        [[nodiscard]] bool in_code(size_t offset) const;

        struct Indexer;
    };
}
#endif
