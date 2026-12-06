# Tree-sitter for Vulp

Build and test the grammar with Tree-sitter CLI 0.26.9 and Node.js.

```sh
tree-sitter generate --abi 14
tree-sitter test
tree-sitter parse --quiet ../examples/*.vp ../tests/e2e/*.vp
tree-sitter query queries/highlights.scm ../examples/02_fib_dp.vp
```

For Neovim on Linux or macOS, install the parser and highlights into a directory on
`runtimepath`. Run the following from this directory, after generating the parser.

```sh
config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/nvim"
mkdir -p "$config_dir/parser" "$config_dir/queries/vulp"
tree-sitter build --output "$config_dir/parser/vulp.so"
cp queries/highlights.scm "$config_dir/queries/vulp/highlights.scm"
```

Enable highlighting in your Neovim configuration.

```lua
vim.filetype.add({ extension = { vp = "vulp" } })
vim.api.nvim_create_autocmd("FileType", {
  pattern = "vulp",
  callback = function() vim.treesitter.start() end,
})
```
