// ms: allow_effect std.system.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.clock.read
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run

// The `ms lsp` subcommand: speaks LSP on standard input and output until the client
// exits, supervised by a parent process that restarts the worker on crash.
import (
	Command from "@std/cli/command.ms",
	environment from "@std/os/env.ms",

	serve from "./serve.ms",
	supervise from "./supervisor.ms",
)

// `version` is the `.msversion` text the server reports in `serverInfo`.
export fn lsp_command(version &String) Command {
	own := version.clone()

	return Command(
		name: "lsp",
		about: "Run the language server on standard input and output",
		exec: m => {
			env := environment().get_or(Map[String, String]())
			if env.contains("MS_LSP_WORKER") {
				return ok(serve(own.clone()))

			} return ok(supervise())
		}
	)
}
