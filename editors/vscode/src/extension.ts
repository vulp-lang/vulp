import * as fs from 'node:fs';
import * as path from 'node:path';
import * as vscode from 'vscode';
import { LanguageClient, TransportKind } from 'vscode-languageclient/node';

let client: LanguageClient | undefined;

export async function activate(context: vscode.ExtensionContext): Promise<void> {
    const binary = process.platform === 'win32' ? 'vulp-lsp.exe' : 'vulp-lsp';
    const configuredPath = vscode.workspace.getConfiguration('vulp').get<string>('server.path');
    const command = configuredPath || context.asAbsolutePath(path.join('bin', binary));
    const output = vscode.window.createOutputChannel('Vulp Language Server');
    context.subscriptions.push(output);

    if (!path.isAbsolute(command) || !fs.existsSync(command)) {
        void vscode.window.showErrorMessage(
            'Vulp language server could not be found. Set vulp.server.path to an absolute path to vulp-lsp.',
        );
        return;
    }

    client = new LanguageClient(
        'vulp',
        'Vulp Language Server',
        { command, transport: TransportKind.stdio },
        { documentSelector: [{ language: 'vulp' }], outputChannel: output },
    );
    await client.start();
}

export async function deactivate(): Promise<void> {
    await client?.stop();
}
