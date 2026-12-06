const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { runTests, runVSCodeCommand } = require('@vscode/test-electron');

async function main(vsix) {
    const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'vulp-vscode-test-'));
    const extensions = path.join(profile, 'extensions');
    const launchArgs = [
        '--extensions-dir=' + extensions,
        '--user-data-dir=' + path.join(profile, 'user'),
    ];
    try {
        let extensionDevelopmentPath = path.join(__dirname, '..');
        if (vsix) {
            await runVSCodeCommand([...launchArgs, '--install-extension', path.resolve(vsix)]);
            const extension = fs.readdirSync(extensions, { withFileTypes: true })
                .find((entry) => entry.isDirectory() && entry.name.startsWith('vulp-lang.vulp-'));
            if (!extension) throw new Error('The VSIX was not installed');
            extensionDevelopmentPath = path.join(extensions, extension.name);
        }

        await runTests({
            extensionDevelopmentPath,
            extensionTestsPath: path.join(__dirname, 'smoke.cjs'),
            launchArgs: [...launchArgs, '--disable-extensions'],
        });
    } finally {
        fs.rmSync(profile, { recursive: true, force: true, maxRetries: 3, retryDelay: 200 });
    }
}

main(process.argv[2]).catch((error) => {
    console.error(error);
    process.exitCode = 1;
});
