const assert = require('node:assert/strict');
const vscode = require('vscode');

async function until(check, message) {
    const deadline = Date.now() + 8000;
    while (!check()) {
        if (Date.now() > deadline) throw new Error(message);
        await new Promise((resolve) => setTimeout(resolve, 50));
    }
}

async function run() {
    const extension = vscode.extensions.getExtension('vulp-lang.vulp');
    assert(extension, 'Packaged extension is available');
    const uri = vscode.Uri.parse('untitled:editor-test.vp');
    const document = await vscode.workspace.openTextDocument(uri);
    assert.equal(document.languageId, 'vulp');
    const editor = await vscode.window.showTextDocument(document);
    await extension.activate();

    await editor.edit((edit) => edit.insert(new vscode.Position(0, 0), 'println(missing);'));
    await until(() => vscode.languages.getDiagnostics(uri).some((d) => d.message.includes('missing')),
        'An unsaved error should produce a diagnostic');

    const source = 'int value = 1;\n{\n    int value = 2;\n    println(value);\n}';
    await editor.edit((edit) => edit.replace(new vscode.Range(0, 0, 0, document.lineAt(0).text.length), source));
    assert(document.isDirty);
    await until(() => vscode.languages.getDiagnostics(uri).length === 0, 'Fixing the buffer should clear the diagnostic');

    const locations = await vscode.commands.executeCommand('vscode.executeDefinitionProvider',
        uri, new vscode.Position(3, 13));
    assert.equal(locations.length, 1);
    const range = locations[0].range ?? locations[0].targetSelectionRange;
    assert.equal(range.start.line, 2);
    assert.equal(range.start.character, 8);
}

module.exports = { run };
