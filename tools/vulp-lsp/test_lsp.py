"""Exercise the server as a stdio LSP client, using unsaved buffer content."""

import json
import subprocess
import sys


URI = "file:///not-on-disk/vulp%20test.vp"


def check_server(executable):
    with subprocess.Popen([executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
        def send(method, params=None, request_id=None):
            message = {"jsonrpc": "2.0", "method": method}
            if params is not None:
                message["params"] = params
            if request_id is not None:
                message["id"] = request_id
            body = json.dumps(message, ensure_ascii=False).encode()
            server.stdin.write(f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
            server.stdin.flush()

        def receive():
            header = server.stdout.readline()
            assert header.startswith(b"Content-Length: "), header
            assert server.stdout.readline() == b"\r\n"
            return json.loads(server.stdout.read(int(header.split(b":", 1)[1])))

        def request(method, request_id, params=None, error_code=None):
            send(method, params, request_id)
            response = receive()
            assert response["id"] == request_id, response
            if error_code is not None:
                assert response["error"]["code"] == error_code, response
                return response["error"]["message"]
            return response["result"]

        def diagnostics(version=None):
            message = receive()
            assert message["method"] == "textDocument/publishDiagnostics", message
            params = message["params"]
            assert params["uri"] == URI and params.get("version") == version, params
            return params["diagnostics"]

        def change(version, text):
            send("textDocument/didChange", {
                "textDocument": {"uri": URI, "version": version}, "contentChanges": [{"text": text}]
            })
            return diagnostics(version)

        capabilities = request("initialize", 1, {"capabilities": {
            "workspace": {"workspaceEdit": {"documentChanges": True}},
            "textDocument": {"documentSymbol": {"hierarchicalDocumentSymbolSupport": True}},
        }})["capabilities"]
        assert capabilities["textDocumentSync"]["change"] == 1
        assert capabilities["positionEncoding"] == "utf-16"
        assert capabilities["referencesProvider"]
        assert capabilities["renameProvider"]["prepareProvider"]
        assert capabilities["signatureHelpProvider"]["triggerCharacters"] == ["(", ","]
        assert capabilities["completionProvider"]["triggerCharacters"] == ["."]
        assert capabilities["codeActionProvider"]["codeActionKinds"] == ["quickfix"]
        send("initialized", {})
        send("textDocument/didOpen", {"textDocument": {
            "uri": URI, "version": 1, "languageId": "vulp", "text": 'print("🙂", unknown);\r\n'
        }})
        first, = diagnostics(1)
        assert first["code"] == "semantic" and "unknown" in first["message"], first
        assert first["range"] == {
            "start": {"line": 0, "character": 12}, "end": {"line": 0, "character": 19},
        }, first

        syntax, = change(2, "int n = 1")
        assert syntax["code"] == "parser", syntax
        assert syntax["range"]["start"] == {"line": 0, "character": 9}, syntax
        lexical, = change(3, 'print("🙂", @);\r\n')
        assert lexical["code"] == "lexer", lexical
        assert lexical["range"] == {
            "start": {"line": 0, "character": 12}, "end": {"line": 0, "character": 13},
        }, lexical

        source = (
            "int value = 1;\n"
            "struct Point { int x; }\n"
            "fn result(int arg) -> int {\n"
            "    int value = arg;\n"
            '    print("🙂", value);\n'
            "    Point p = Point(value);\n"
            "    return p.x;\n"
            "}\n"
            "println(result(value));\n"
        )
        assert change(4, source) == []
        document = {"textDocument": {"uri": URI}}
        symbols = request("textDocument/documentSymbol", "symbols", document)
        assert [s["name"] for s in symbols] == ["value", "Point", "result"], symbols
        assert symbols[2]["range"]["end"] == {"line": 7, "character": 1}, symbols[2]
        assert symbols[2]["detail"] == "fn result(i64 arg) -> i64", symbols[2]
        field, = symbols[1]["children"]
        assert field["name"] == "x" and field["kind"] == 8 and field["detail"] == "i64", field

        def at(method, line, character, error_code=None, **params):
            return request("textDocument/" + method, 10, {
                **document, "position": {"line": line, "character": character}, **params,
            }, error_code)

        def starts(locations):
            return [(item["range"]["start"]["line"], item["range"]["start"]["character"])
                    for item in locations]

        hover = at("hover", 4, 17)
        assert hover["contents"]["value"] == "i64 value", hover
        assert hover["range"]["start"] == {"line": 4, "character": 16}, hover
        for use, definition in [
            ((4, 17), (3, 8)),  # shadowed local
            ((8, 16), (0, 4)),  # global with the same name
            ((8, 9), (2, 3)),   # function call
            ((5, 4), (1, 7)),   # named type
            ((5, 14), (1, 7)),  # constructor
            ((6, 13), (1, 19)), # struct field
        ]:
            target = at("definition", *use)
            assert target["uri"] == URI
            assert target["range"]["start"] == dict(zip(("line", "character"), definition)), target
        assert at("hover", 4, 21) is None
        assert starts(at("references", 4, 17, context={"includeDeclaration": True})) == [(3, 8), (4, 16), (5, 20)]
        assert starts(at("references", 8, 16, context={"includeDeclaration": False})) == [(8, 15)]
        assert starts(at("references", 5, 14, context={"includeDeclaration": True})) == [(1, 7), (5, 4), (5, 14)]
        assert starts(at("references", 6, 13, context={"includeDeclaration": True})) == [(1, 19), (6, 13)]
        assert at("prepareRename", 4, 17)["placeholder"] == "value"
        renamed, = at("rename", 4, 17, newName="local_value")["documentChanges"]
        assert renamed["textDocument"] == {"uri": URI, "version": 4}
        assert starts(renamed["edits"]) == [(3, 8), (4, 16), (5, 20)]
        assert all(edit["newText"] == "local_value" for edit in renamed["edits"])
        fields, = at("rename", 6, 13, newName="coordinate")["documentChanges"]
        assert starts(fields["edits"]) == [(1, 19), (6, 13)]
        struct, = at("rename", 5, 14, newName="Coordinate")["documentChanges"]
        assert starts(struct["edits"]) == [(1, 7), (5, 4), (5, 14)]
        function, = at("rename", 8, 9, newName="calculate")["documentChanges"]
        assert starts(function["edits"]) == [(2, 3), (8, 8)]
        for invalid in ["fn", "i8", "2value", "two names"]:
            assert "identifier" in at("rename", 4, 17, -32803, newName=invalid)
        assert "conflict" in at("rename", 4, 17, -32803, newName="p")

        # A stale notification must neither replace the snapshot nor publish new diagnostics.
        send("textDocument/didChange", {
            "textDocument": {"uri": URI, "version": 3}, "contentChanges": [{"text": "@"}]
        })
        assert at("hover", 4, 17) == hover

        carriage_return, = change(5, 'print("🙂");\rprintln(missing);')
        assert carriage_return["range"]["start"] == {"line": 1, "character": 8}, carriage_return
        assert change(6, "int outer = 1;\n{\n int inner = 2;\n println(inner, outer);\n}\n") == []
        assert "change which declaration" in at("rename", 3, 10, -32803, newName="outer")

        calls = ('fn choose(int a, int& b) -> int { return a + b; }\n'
                 'int result = 0;\nchoose(max(1, 2), result);\n')
        assert change(7, calls) == []
        inner = at("signatureHelp", 2, 14)
        assert inner["activeParameter"] == 1 and inner["signatures"][0]["label"].startswith("max("), inner
        outer = at("signatureHelp", 2, 18)
        assert outer["activeParameter"] == 1, outer
        assert outer["signatures"][0]["parameters"][1]["label"] == "i64& b", outer
        assert change(8, calls.replace("result);", ""))
        assert at("signatureHelp", 2, 18) == outer

        incomplete = ('struct Point { int x; string label; }\n'
                      'int global = 0;\nfn open(int arg) {\n'
                      '    int local = arg;\n    {\n        string local = "shadow";\n'
                      '        lo\n    }\n    lo\n    Point p;\n'
                      '    vec<int> v;\n    println(p.\n')
        assert change(9, incomplete)
        inner, = at("completion", 6, 10)
        assert inner["label"] == "local" and inner["detail"] == "string local", inner
        outer, = at("completion", 8, 6)
        assert outer["label"] == "local" and outer["detail"] == "i64 local", outer
        assert outer["textEdit"]["range"]["start"]["character"] == 4
        assert {i["label"] for i in at("completion", 11, 14)} == {"x", "label"}

        assert change(10, "vec<int> v;\nv.\n")
        assert {i["label"] for i in at("completion", 1, 2)} == {"len", "back", "sort", "push", "pop", "clear"}
        assert change(11, "map<string, int> m;\nm.has(\n")
        method = at("signatureHelp", 1, 6)
        assert method["signatures"][0]["label"] == ".has(string key) -> bool", method
        assert change(12, 'int global = 0;\n{ int inner = 1; }\n# not code\n') == []
        labels = {i["label"] for i in at("completion", 2, 0)}
        assert {"global", "struct", "min", "i64"} <= labels and "inner" not in labels, labels
        assert at("completion", 2, 5) == []

        semicolon, = change(13, 'string value = "🙂\\n" # keep this comment\nprintln(value);\n')
        assert semicolon["range"]["start"] == {"line": 0, "character": 21}, semicolon
        action_params = {**document, "range": semicolon["range"], "context": {"diagnostics": [semicolon]}}
        action, = request("textDocument/codeAction", 26, action_params)
        assert action["kind"] == "quickfix" and action["isPreferred"], action
        fixed, = action["edit"]["documentChanges"]
        assert fixed["textDocument"] == {"uri": URI, "version": 13}
        assert fixed["edits"] == [{"range": semicolon["range"], "newText": ";"}], fixed
        assert request("textDocument/codeAction", 27, {**action_params, "context": {"only": ["refactor"]}}) == []
        assert at("prepareRename", 1, 10) is None
        assert change(14, 'string value = "🙂\\n"; # keep this comment\nprintln(value);\n') == []
        assert request("textDocument/codeAction", 28, action_params) == []

        incomplete_call, = change(15, "println(1")
        assert "close the print arguments" in incomplete_call["message"], incomplete_call
        assert request("textDocument/codeAction", 29, {
            **document, "range": incomplete_call["range"], "context": {"diagnostics": [incomplete_call]},
        }) == []
        assert change(16, "pq<u128, string> q;\nq.\n")
        assert {i["label"] for i in at("completion", 1, 2)} == {"len", "empty", "top", "priority", "push", "pop"}
        assert change(17, 'pq<u128, string> q;\nq.push(1, "x");\nprintln(modpow(2, 3, 7));\n') == []
        push = at("signatureHelp", 1, 10)
        assert push["activeParameter"] == 1 and push["signatures"][0]["label"] == ".push(u128 priority, string value)", push
        math = at("signatureHelp", 2, 22)
        assert math["activeParameter"] == 2 and math["signatures"][0]["label"].startswith("modpow("), math
        labels = {i["label"] for i in at("completion", 3, 0)}
        assert {"pq", "gcd", "lcm", "isqrt", "modpow"} <= labels, labels
        send("textDocument/didClose", document)
        assert diagnostics() == []
        assert at("definition", 4, 17) is None
        assert request("shutdown", 99) is None
        send("exit")
        assert server.wait(timeout=5) == 0


if __name__ == "__main__":
    check_server(sys.argv[1])
