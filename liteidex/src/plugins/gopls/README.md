# Gopls plugin

This plugin owns the persistent `gopls serve` process and the LSP document
state for Go editors. It provides completion, navigation, references,
implementations, diagnostics, hover, signature help, rename, formatting, code
actions, and import edits.

The existing `golangcode` and `golangedit` backends remain available as legacy
fallbacks. When gopls initializes successfully, the plugin pauses gocode
completion. If gopls is unavailable or exits unexpectedly, gocode completion is
restored.

LiteIDE follows gopls's workspace file-watch registrations. It uses the same
`QFileSystemWatcher` mechanism as LiteIDE's editor file manager. It batches
create, change, and delete notifications after file and directory events,
including changes to unopened files in local modules listed in `go.work`.
Open buffers retain the editor's normal reload and unsaved-change behavior.

The regression tests are in `liteidex/tests/gopls_filewatcher`. Build the
`.pro` file with `qmake` and `make`, then run `./tst_gopls_filewatcher`.
The integration test uses `gopls` on `PATH` or `LITEIDE_TEST_GOPLS`.
