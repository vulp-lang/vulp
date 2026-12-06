# Vulp for VS Code

Open a `.vp` file for syntax highlighting and live compiler diagnostics. The desktop
extension starts the bundled `vulp-lsp` automatically.

- Use **Find All References** and **Rename Symbol** for declarations in the current file.
  Rename checks for scope conflicts before returning edits and requires an error-free buffer.
- Signature help shows the active argument for functions, constructors, built-ins, and
  supported methods. Completion suggests visible names, types, keywords, and members after `.`.
- The Outline includes function signatures and groups fields under their structs.
- Use **Quick Fix** on a missing statement terminator to insert `;` when the parser
  identifies a complete statement. Hover and go-to-definition are also available.

## Build from source

From the Vulp repository root, with a C++20 compiler, CMake, LLVM 18 development headers,
and Node.js 22 installed, run the following commands.

```sh
cmake -S . -B build-editor -DVULP_EDITOR_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-editor --config Release
cmake --install build-editor --config Release --component vulp-editor --prefix editors/vscode
cd editors/vscode
npm ci
npm run compile
npm test
```

If CMake cannot find LLVM, pass `-DVULP_LLVM_DIR=/path/to/lib/cmake/llvm` when configuring.
You can open an Extension Development Host with
`code --extensionDevelopmentPath="$PWD"` from the extension directory. To use a separate
local server, set `vulp.server.path` in your VS Code user settings.

## Release

Run the **Editor tooling** GitHub Actions workflow to build and test platform-specific
VSIX packages. With **Publish** disabled, the workflow uploads the packages as artifacts
for testing. Download the artifact for your platform and choose **Extensions: Install
from VSIX…** in the VS Code Command Palette.

To publish, create a Trusted Publishing policy for the Marketplace publisher named in
`package.json`. Use `vulp-lang` as the repository owner, `vulp` as the repository, and
`editor.yml` as the workflow filename. Leave the environment field empty. Run **Editor
tooling** from `main` with **Publish** enabled. Subsequent releases need a new version in
`package.json`. [Marketplace Trusted Publishing guide](https://code.visualstudio.com/api/working-with-extensions/publishing-extension#publish-with-github-actions-and-trusted-publishing)
