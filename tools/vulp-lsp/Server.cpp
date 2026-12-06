#include "Document.hpp"

#include <charconv>
#include <cstdio>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <llvm/ADT/StringSwitch.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/raw_ostream.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <pthread.h>
#endif

namespace {
using namespace Lsp;
using llvm::json::Array;
using llvm::json::Object;
using llvm::json::Value;

constexpr size_t max_message_bytes = 16 * 1024 * 1024;
constexpr size_t max_header_bytes = 8 * 1024;

bool content_length_header(std::string_view name) {
    constexpr std::string_view expected = "content-length";
    if (name.size() != expected.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != expected[i]) return false;
    }
    return true;
}

std::optional<std::string> receive() {
    std::optional<size_t> length;
    size_t header_bytes = 0;
    std::string line;
    for (;;) {
        const int c = std::cin.get();
        if (c == EOF && header_bytes == 0) return std::nullopt;
        if (c == EOF || ++header_bytes > max_header_bytes) {
            throw std::runtime_error("invalid LSP header");
        }
        if (c != '\n') {
            line += static_cast<char>(c);
            continue;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        const auto colon = line.find(':');
        if (colon == std::string::npos) throw std::runtime_error("invalid LSP header");
        if (content_length_header(std::string_view(line).substr(0, colon))) {
            const auto first = line.find_first_not_of(" \t", colon + 1);
            if (length || first == std::string::npos) throw std::runtime_error("invalid Content-Length");
            const auto last = line.find_last_not_of(" \t") + 1;
            size_t bytes = 0;
            const auto [end, error] = std::from_chars(line.data() + first, line.data() + last, bytes);
            if (error != std::errc{} || end != line.data() + last || bytes > max_message_bytes) {
                throw std::runtime_error("invalid Content-Length");
            }
            length = bytes;
        }
        line.clear();
    }
    if (!length) throw std::runtime_error("missing Content-Length");
    std::string payload(*length, '\0');
    if (!std::cin.read(payload.data(), static_cast<std::streamsize>(payload.size()))) {
        throw std::runtime_error("truncated LSP message");
    }
    return payload;
}

void send(Object message) {
    std::string body;
    llvm::raw_string_ostream stream(body);
    stream << Value(std::move(message));
    const auto& payload = stream.str();
    std::cout << "Content-Length: " << payload.size() << "\r\n\r\n" << payload << std::flush;
}

void reply(const Value& id, Value result) {
    send(Object{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
}

void error(const Value& id, int code, const char* message) {
    send(Object{{"jsonrpc", "2.0"}, {"id", id}, {"error", Object{{"code", code}, {"message", message}}}});
}

void publish(const std::string& uri, const Document* document) {
    Object params{{"uri", uri}, {"diagnostics", document ? document->diagnostics() : Array{}}};
    if (document) params["version"] = document->version();
    send(Object{{"jsonrpc", "2.0"}, {"method", "textDocument/publishDiagnostics"}, {"params", std::move(params)}});
}

std::optional<Position> read_position(const Object* pos) {
    if (!pos) return std::nullopt;
    const auto line = pos->getInteger("line");
    const auto character = pos->getInteger("character");
    if (!line || !character || *line < 0 || *character < 0) return std::nullopt;
    return Position{*line, *character};
}

const Object* child(const Object* parent, llvm::StringRef field) {
    return parent ? parent->getObject(field) : nullptr;
}

bool wants_quickfix(const Object* context) {
    const auto* only = context ? context->getArray("only") : nullptr;
    if (!only) return true;
    for (const auto& kind : *only) {
        if (const auto type = kind.getAsString(); type && (type->empty() || *type == "quickfix")) return true;
    }
    return false;
}

class Server {
    enum class State { Starting, Ready, Shutdown };
    State state = State::Starting;
    std::map<std::string, Document> documents;
    bool hierarchical_symbols = false;
    bool versioned_edits = false;

    void notification(llvm::StringRef method, const Object* params) {
        if (!params || state != State::Ready) return;
        const auto* text_document = params->getObject("textDocument");
        if (!text_document) return;
        const auto uri_value = text_document->getString("uri");
        if (!uri_value || uri_value->empty()) return;
        const auto uri = uri_value->str();

        if (method == "textDocument/didClose") {
            if (documents.erase(uri)) publish(uri, nullptr);
            return;
        }
        const auto version = text_document->getInteger("version");
        if (!version) return;

        if (method == "textDocument/didOpen") {
            const auto text = text_document->getString("text");
            if (!text) return;
            auto [doc, inserted] = documents.try_emplace(uri, uri, *version, text->str());
            if (inserted) publish(uri, &doc->second);
        } else if (method == "textDocument/didChange") {
            const auto doc = documents.find(uri);
            const auto* changes = params->getArray("contentChanges");
            if (doc == documents.end() || *version <= doc->second.version() || !changes || changes->empty()) {
                return;
            }
            const auto* change = changes->back().getAsObject();
            if (!change || change->get("range")) return;
            const auto text = change->getString("text");
            if (!text) return;
            doc->second = Document(uri, *version, text->str());
            publish(uri, &doc->second);
        }
    }

    void request(llvm::StringRef method, const Object* params, const Value& id) {
        if (method == "initialize" && state == State::Starting) {
            const auto* capabilities = child(params, "capabilities");
            const auto* symbol = child(child(capabilities, "textDocument"), "documentSymbol");
            hierarchical_symbols = symbol && symbol->getBoolean("hierarchicalDocumentSymbolSupport").value_or(false);
            const auto* edit = child(child(capabilities, "workspace"), "workspaceEdit");
            versioned_edits = edit && edit->getBoolean("documentChanges").value_or(false);
            state = State::Ready;
            reply(id, Object{{"capabilities", Object{
                {"positionEncoding", "utf-16"},
                {"textDocumentSync", Object{{"openClose", true}, {"change", 1}}},
                {"documentSymbolProvider", true}, {"hoverProvider", true}, {"definitionProvider", true},
                {"referencesProvider", true}, {"renameProvider", Object{{"prepareProvider", true}}},
                {"completionProvider", Object{{"triggerCharacters", Array{"."}}}},
                {"signatureHelpProvider", Object{{"triggerCharacters", Array{"(", ","}}}},
                {"codeActionProvider", Object{{"codeActionKinds", Array{"quickfix"}}}}}},
                {"serverInfo", Object{{"name", "vulp-lsp"}}}});
            return;
        }
        if (state == State::Starting) return error(id, -32002, "Server not initialized");
        if (state == State::Shutdown || method == "initialize") return error(id, -32600, "Invalid request");
        if (method == "shutdown") {
            state = State::Shutdown;
            reply(id, nullptr);
            return;
        }
        enum class Feature { Unknown, Symbols, Hover, Definition, References, PrepareRename,
                             Rename, Completion, Signature, CodeAction };
        const auto feature = llvm::StringSwitch<Feature>(method)
            .Case("textDocument/documentSymbol", Feature::Symbols)
            .Case("textDocument/hover", Feature::Hover)
            .Case("textDocument/definition", Feature::Definition)
            .Case("textDocument/references", Feature::References)
            .Case("textDocument/prepareRename", Feature::PrepareRename)
            .Case("textDocument/rename", Feature::Rename)
            .Case("textDocument/completion", Feature::Completion)
            .Case("textDocument/signatureHelp", Feature::Signature)
            .Case("textDocument/codeAction", Feature::CodeAction)
            .Default(Feature::Unknown);
        if (feature == Feature::Unknown) return error(id, -32601, "Method not found");

        const auto* text_document = child(params, "textDocument");
        if (!text_document) return error(id, -32602, "Expected a text document");
        const auto uri_value = text_document->getString("uri");
        if (!uri_value) return error(id, -32602, "Expected a document URI");
        const auto uri = uri_value->str();
        const auto found = documents.find(uri);
        const auto* doc = found == documents.end() ? nullptr : &found->second;
        if (feature == Feature::Symbols) {
            return reply(id, doc ? doc->symbols(uri, hierarchical_symbols) : Array{});
        }
        if (feature == Feature::CodeAction) {
            const auto* range = child(params, "range");
            const auto start = read_position(child(range, "start"));
            const auto end = read_position(child(range, "end"));
            if (!start || !end || end->line < start->line ||
                (end->line == start->line && end->character < start->character)) {
                return error(id, -32602, "Expected a valid range");
            }
            return reply(id, doc && wants_quickfix(child(params, "context"))
                ? doc->code_actions(uri, {*start, *end}, versioned_edits) : Array{});
        }

        const auto pos = read_position(child(params, "position"));
        if (!pos) return error(id, -32602, "Expected a valid position");
        if (feature == Feature::Completion) {
            return reply(id, doc ? doc->completion(*pos) : Array{});
        }
        if (feature == Feature::Signature) {
            return reply(id, doc ? doc->signature_help(*pos) : Value(nullptr));
        }
        const auto* binding = doc ? doc->binding_at(*pos) : nullptr;
        if (feature == Feature::References) {
            const auto* context = child(params, "context");
            return reply(id, binding ? doc->references(uri, *binding,
                context && context->getBoolean("includeDeclaration").value_or(false)) : Array{});
        }
        if (feature == Feature::PrepareRename) {
            return reply(id, binding && doc->can_rename() ? doc->prepare_rename(*binding) : Value(nullptr));
        }
        if (feature == Feature::Rename) {
            const auto name = params->getString("newName");
            if (!name) return error(id, -32602, "Expected a new name");
            if (!binding) return error(id, -32803, "No renamable Vulp symbol at this position");
            auto result = doc->rename(uri, *binding, std::string_view(name->data(), name->size()), versioned_edits);
            if (!result) {
                const auto message = llvm::toString(result.takeError());
                return error(id, -32803, message.c_str());
            }
            return reply(id, std::move(*result));
        }
        if (!binding) return reply(id, nullptr);
        if (feature == Feature::Definition) {
            return reply(id, Object{{"uri", uri}, {"range", binding->definition.json()}});
        }
        reply(id, Object{{"contents", Object{{"kind", "plaintext"}, {"value", binding->description}}},
                         {"range", binding->use.json()}});
    }

public:
    int run() {
        while (auto payload = receive()) {
            if (!llvm::json::isUTF8(*payload)) {
                error(nullptr, -32700, "Invalid UTF-8");
                continue;
            }
            auto message = llvm::json::parse(*payload);
            if (!message) {
                llvm::consumeError(message.takeError());
                error(nullptr, -32700, "Parse error");
                continue;
            }
            const auto* object = message->getAsObject();
            const auto method = object ? object->getString("method") : std::nullopt;
            const auto* id = object ? object->get("id") : nullptr;
            if (!method || object->getString("jsonrpc") != "2.0" ||
                (id && !id->getAsNull() && !id->getAsString() && !id->getAsInteger())) {
                error(nullptr, -32600, "Invalid request");
                continue;
            }
            const auto* params = object->getObject("params");
            if (id) {
                request(*method, params, *id);
            } else {
                if (*method == "exit") return state == State::Shutdown ? 0 : 1;
                notification(*method, params);
            }
        }
        return state == State::Shutdown ? 0 : 1;
    }
};

int serve() {
    try {
        return Server().run();
    } catch (const std::exception& e) {
        std::cerr << "vulp-lsp: " << e.what() << '\n';
        return 1;
    }
}
}

int main() {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    return serve();
#else
    // The compiler also uses a large stack for parsing and checking deep expressions.
    pthread_attr_t attrs;
    if (pthread_attr_init(&attrs) != 0) return 1;
    pthread_t thread;
    int result = 1;
    const bool started = pthread_attr_setstacksize(&attrs, size_t{1} << 30) == 0 &&
        pthread_create(&thread, &attrs, [](void* output) -> void* {
            *static_cast<int*>(output) = serve();
            return nullptr;
        }, &result) == 0;
    pthread_attr_destroy(&attrs);
    if (!started) {
        std::cerr << "vulp-lsp: could not start language server thread\n";
        return 1;
    }
    pthread_join(thread, nullptr);
    return result;
#endif
}
