// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.clock.read

// The `ms lsp` subcommand: speaks LSP on standard input and output until the client
// exits.
import (
	Command from "@std/cli/command.ms",

	serve from "./serve.ms",
)

// `version` is the `.msversion` text the server reports in `serverInfo`.
export fn lsp_command(version String) Command {
	own := version.clone()
	return Command(
		name: "lsp",
		about: "Run the language server on standard input and output",
		exec: m => ok(serve(own.clone())),
	)
}
