// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// `ms1 map <file.ms|ms.toml> [--view v] [--entity name] [--depth n] [--format name] [-o file] [--json]`:
// a view of the checked program as an outline, Mermaid or JSON
// (src/cli/diagram_command.c).
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	working_directory from "@std/os/env.ms",
	canonicalize, write_file from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",

	check_file_report, load_checked from "./check_file.ms",
	map_project from "@tooling/map_calls.ms",
	map_render from "@tooling/map_render.ms",
)

VIEWS := [
	"overview", "calls", "effects", "errors", "modules", "flow", "scope", "tasks",
	"types", "world", "ownership", "class", "mutability"
]

type MapOptions {
	target String
	view String = "calls"
	entity String = ""
	depth Int = 0
	format String = "text"
	output String = ""
	json Bool = false
}

fn say(text String) Void {
	void stderr().write(f"{text}\n").get()
}

fn run_map(options MapOptions) Int! {
	if not VIEWS.contains(options.view) {
		say(
			f"unknown --view \"{options.view}\" for ms map; use overview, calls, effects, errors, modules, flow, scope, tasks, types, ownership"
		)
		return ok(2)
	}

	report := check_file_report(options.target, options.json, false)

	if report.code != 0 {
		if options.json { print(report.out.clone()) }
		void stderr().write(report.err.clone()).get()
		return ok(report.code)
	}

	manifest := options.target.ends_with("ms.toml")
	loaded := load_checked(options.target, false)

	if loaded.is_error() {
		say(f"ms map: {loaded.err().message}")
		return ok(1)
	}

	project := loaded.get().clone()
	root := if manifest {
		dirname(canonicalize(options.target.clone()).get_or(options.target.clone()))
	} else {
		working_directory().get_or("")
	}
	rendered := map_render(
		map_project(project.graph.clone(), project.hir.clone(), root),
		options.view,
		options.entity,
		options.depth,
		if options.format == "mermaid" { "mermaid" } else { "ascii" },
		options.json,
	)

	if not rendered.ok {
		say(f"ms map: {rendered.text}")
		return ok(1)
	}

	if options.output.is_empty() {
		void stdout().write(rendered.text.clone()).get()
		return ok(0)
	}

	written := write_file(options.output.clone(), rendered.text.clone(), true).wait()

	if written.is_error() {
		say(
			f"ms map: cannot write {options.output}; check that the directory exists and is writable"
		)
		return ok(1)
	}

	return ok(0)
}

export fn map_command() Command {
	return command[MapOptions](
		name: "map",
		about: "Show the structure of a checked program",
		flags: [
			Flag(
				"view",
				default: "calls",
				help: "overview, calls, effects, errors, modules, types or world",
			),
			Flag(
				"entity",
				default: "",
				help: "Root the view at one declaration or module",
			),
			Flag(
				"depth",
				FlagKind.Int,
				default: "0",
				help: "Expansion depth for a view (default 3)",
			),
			Flag(
				"format",
				default: "text",
				help: "text (default) or mermaid",
				choices: ["text", "mermaid"],
			),
			Flag(
				"output",
				short: "o",
				default: "",
				help: "Write the view to a file",
			),
			Flag(
				"json",
				FlagKind.Bool,
				help: "Emit a versioned diagram tree",
			),
		],
		args: [Arg("target", help: "The .ms file or ms.toml")],
		run: options => run_map(options),
	)
}
