// ms: allow_effect std.clock.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// `ms1 map <file.ms|ms.toml> [--view v] [--entity name] [--depth n] [--format name] [-o file] [--json]`:
// a view of the checked program as an outline, Mermaid or JSON
// (src/cli/diagram_command.c).
import (
	BytesBuilder from "@std/bytes.ms",
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdin, stdout from "@std/io/io.ms",
	working_directory from "@std/os/env.ms",
	canonicalize, exists, read_file, write_file from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",

	CheckedProject,
	check_file_report,
	load_checked,
	load_checked_overlay from "./check_file.ms",
	diff_parse from "@tooling/diff.ms",
	map_project, module_paths from "@tooling/map_calls.ms",
	MapModel from "@tooling/map_facts.ms",
	map_hints from "@tooling/map_hints.ms",
	PageChanges, PageSource, page_data, page_html from "@tooling/map_html.ms",
	PAGE_BODY from "@tooling/map_page.ms",
	MapOutput, map_render from "@tooling/map_render.ms",
	diff_report,
	project_report,
	report_render,
	review_explain,
	review_explain_json from "@tooling/report.ms",
	ReviewOptions from "@tooling/report_text.ms",
	DiffInput, ReviewModel, compare_facts from "@tooling/review.ms",
	diff_setup from "@tooling/review_diff.ms",
	review_model from "@tooling/review_model.ms",
)

VIEWS := [
	"overview", "calls", "effects", "errors", "modules", "flow", "scope", "tasks",
	"types", "world", "ownership", "class", "mutability", "review"
]

type MapOptions {
	target String
	view String = "calls"
	entity String = ""
	depth Int = 0
	format String = "text"
	output, diff, explain, effect String = ""
	all, json Bool = false
}

fn say(text String) Void {
	void stderr().write(f"{text}\n").get()
}

fn read_stdin() String! {
	var input = stdin()
	var all = BytesBuilder()

	while true {
		chunk := input.next()?
		if chunk == null { break }

		all.append_bytes(chunk)
	}

	return ok(all.drain_string() or "")
}

// What a diff changed, or the status of a problem already said.
type DiffOutcome {
	changes PageChanges = PageChanges()
	base ReviewModel = ReviewModel()
	input DiffInput = DiffInput()
	status Int = 0
}

fn diff_failed(message String) DiffOutcome {
	say(f"ms map --view review: {message}")
	return DiffOutcome(status: 2)
}

fn present(path String) Bool => exists(path.clone()).get_or(false)

fn read_text(path String) String? {
	raw := read_file(path.clone()).wait()
	if raw.is_error() { return null }

	return raw.get().into_string()
}

fn diff_text(source String) String? {
	if source != "-" { return read_text(source) }

	read := read_stdin()
	if read.is_error() { return null }

	return read.get().clone()
}

fn project_model(checked CheckedProject, root String) MapModel {
	return map_project(checked.graph.clone(), checked.hir.clone(), root)
}

// What the diff in `options.diff` changed in the project at `root`, whose head program
// is
// `head`: the findings and the changed lines, as a diff review ranks them.
fn diff_changes(options MapOptions, root String, head MapModel) DiffOutcome {
	text := diff_text(options.diff)

	if text == null {
		say(f"ms map --view review: cannot read the diff: cannot open {options.diff}")
		return DiffOutcome(status: 2)
	}

	parsed := diff_parse(text)

	if not parsed.error.is_empty() {
		say(
			f"ms map --view review: {parsed.error}; pass a unified diff such as git diff --no-renames main..."
		)
		return DiffOutcome(status: 2)
	}

	setup := diff_setup(parsed.files, root, present, read_text)
	if not setup.error.is_empty() {
		return diff_failed(
			f"diff does not match the tree: {setup.error}; run it from the checkout the diff was made against"
		)
	}

	var input = setup.input.clone()
	var base = ReviewModel()
	loaded := load_checked_overlay(options.target, setup.overlay)

	if not loaded.is_error() and loaded.get().clean {
		input.base_checked = true
		base = review_model(project_model(loaded.get().project, root))
	}

	return DiffOutcome(
		PageChanges(
			compare_facts(base, review_model(head), input),
			input.touched.clone(),
		),
		base,
		input,
	)
}

// The review view: what a change did to the program (or the program's own summary
// without a diff), as text, Markdown or JSON, or one finding in full with `--explain`.
fn review_text(options MapOptions, model MapModel, outcome DiffOutcome) MapOutput {
	format := if options.json {
		"json"
	} else if options.format == "markdown" or options.format == "json" {
		options.format.clone()
	} else {
		"ascii"
	}
	review := ReviewOptions(options.all or options.json, options.effect.clone())
	head := review_model(model)
	if options.diff.is_empty() {
		return MapOutput(true, report_render(project_report(head, review), format))
	}
	if options.explain.is_empty() {
		return MapOutput(
			true,
			report_render(
				diff_report(outcome.base, head, outcome.input, review),
				format,
			),
		)
	}

	findings := compare_facts(outcome.base, head, outcome.input)
	explained := if format == "json" {
		review_explain_json(findings, head, options.explain)
	} else {
		review_explain(findings, head, options.explain)
	}
	if not explained.error.is_empty() { return MapOutput(false, explained.error.clone()) }

	return MapOutput(true, explained.text.clone())
}

// The whole program as one page; with a diff, the entities and findings it changed.
fn html_page(
	project CheckedProject,
	model MapModel,
	root String,
	changes PageChanges?,
) MapOutput! {
	paths := module_paths(project.graph.clone(), root)
	sources := project.graph.modules.filter(m => not m.is_stdlib).map(
		m => PageSource(paths[m.id.to_int()].clone(), m.source.clone())
	)
	hints := map_hints(project.graph.clone(), project.hir.clone(), paths)
	data := page_data(model, sources, hints, changes)?
	return ok(MapOutput(true, page_html(PAGE_BODY, data)))
}

fn run_map(options MapOptions) Int! {
	if not VIEWS.contains(options.view) {
		say(
			f"unknown --view \"{options.view}\" for ms map; use overview, calls, effects, errors, modules, flow, scope, tasks, types, ownership"
		)
		return ok(2)
	}

	if not options.effect.is_empty() and options.diff.is_empty() {
		say(
			"--effect needs --diff; it keeps the findings that reach or permit one effect, e.g. ms map ms.toml --view review --diff change.patch --effect std.net.*"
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
	loaded := load_checked(options.target)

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
	model := map_project(project.graph.clone(), project.hir.clone(), root)
	var changes PageChanges? = null
	var outcome = DiffOutcome()

	if not options.diff.is_empty() {
		outcome = diff_changes(options, root, model)
		if outcome.status != 0 { return ok(outcome.status) }

		if options.view != "review" { changes = outcome.changes.clone() }
	}

	rendered := if options.view == "review" {
		review_text(options, model, outcome)
	} else if options.format == "html" {
		html_page(project, model, root, changes)?
	} else {
		map_render(
			model,
			options.view,
			options.entity,
			options.depth,
			if options.format == "mermaid" { "mermaid" } else { "ascii" },
			options.json,
			changes,
		)
	}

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
				help: "text (default), mermaid, html, or markdown or json for the review view",
				choices: ["text", "mermaid", "html", "markdown", "json"],
			),
			Flag(
				"output",
				short: "o",
				default: "",
				help: "Write the view to a file",
			),
			Flag(
				"diff",
				default: "",
				help: "Mark what a unified diff changed (- reads standard input)",
			),
			Flag(
				"explain",
				default: "",
				help: "Show one finding of a diff review in full (its number or entity)",
			),
			Flag(
				"effect",
				default: "",
				help: "Review only the changes that reach this effect",
			),
			Flag(
				"all",
				FlagKind.Bool,
				help: "Review every change, not only the first few",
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
