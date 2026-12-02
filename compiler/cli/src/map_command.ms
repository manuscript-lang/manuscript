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
	view, entity String = ""
	depth Int = 0
	format, output String = ""
	json, all Bool = false
	explain, effect String = ""
}

fn say(text String) Void {
	void stderr().write(f"{text}\n").get()
}

// What is wrong with the combination of options, as the C `ms map` words it, or null.
fn option_problem(options MapOptions) String? {
	if not options.view.is_empty() and not VIEWS.contains(options.view) {
		return f"unknown --view \"{options.view}\" for ms map; use overview, calls, effects, errors, modules, flow, scope, tasks, types, ownership"
	}
	if (
		not options.format.is_empty()
		and not ["text", "mermaid", "html"].contains(options.format)
	) {
		return f"unknown --format \"{options.format}\" for ms map; use text, mermaid, or html"
	}

	review_only := (
		options.all
		or not options.explain.is_empty()
		or not options.effect.is_empty()
	)
	if review_only and options.view != "review" {
		return "--all, --explain, and --effect are valid only for ms map --view review, not ms map; run 'ms help map' for its options"
	}
	if options.json and not options.format.is_empty() {
		return "--json and --format cannot be combined; --json emits the diagram tree"
	}
	if options.depth != 0 and options.view.is_empty() and options.entity.is_empty() {
		return "--depth needs --view or --entity; run 'ms help map' for examples"
	}

	return null
}

fn run_map(given MapOptions) Int! {
	problem := option_problem(given)

	if problem != null {
		say(problem)
		return ok(2)
	}

	var options = given.clone()
	if options.view.is_empty() { options.view = "calls" }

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
		return ok(if rendered.text.starts_with("no entity named") { 2 } else { 1 })
	}

	if options.output.is_empty() {
		void stdout().write(rendered.text.clone()).get()
		return ok(0)
	}

	written := write_file(options.output.clone(), rendered.text.clone(), true).wait()

	if written.is_error() {
		say(f"cannot write {options.output}")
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
				default: "",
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
				default: "",
				help: "text (default), mermaid or html",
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
			Flag(
				"all",
				FlagKind.Bool,
				help: "With --view review, list every entity",
			),
			Flag(
				"explain",
				default: "",
				help: "With --view review, explain one entity",
			),
			Flag(
				"effect",
				default: "",
				help: "With --view review, show what reaches one effect",
			),
		],
		args: [Arg("target", help: "The .ms file or ms.toml")],
		run: options => run_map(options),
	)
}
