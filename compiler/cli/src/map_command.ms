// ms: allow_effect std.clock.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read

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
	inspect_document from "@tooling/inspect.ms",
	map_project, module_paths from "@tooling/map_calls.ms",
	MapModel from "@tooling/map_facts.ms",
	map_hints from "@tooling/map_hints.ms",
	PageChanges, PageSource, page_data, page_html from "@tooling/map_html.ms",
	PAGE_BODY from "@tooling/map_page.ms",
	MapOutput, canonical_view, map_render from "@tooling/map_render.ms",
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
	"types", "world", "ownership", "class", "mutability", "review", "inspect"
]

type MapOptions {
	file String
	view, entity String = ""
	depth Int = 0
	format, output, diff String = ""
	json, all Bool = false
	explain, effect String = ""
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

	text := all.drain_string()
	if text == null { return error(Error("standard input is not valid UTF-8")) }

	return ok(text)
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

fn present(path String) Bool! => exists(path.clone())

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
	loaded := load_checked_overlay(options.file, setup.overlay)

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
fn review_text(options MapOptions, model MapModel, outcome DiffOutcome) MapOutput! {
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
		return ok(MapOutput(true, report_render(project_report(head, review), format)?))
	}
	if options.explain.is_empty() {
		return ok(
			MapOutput(
				true,
				report_render(
					diff_report(
						outcome.base,
						head,
						outcome.input,
						review,
					),
					format,
				)?,
			)
		)
	}

	findings := compare_facts(outcome.base, head, outcome.input)
	explained := if format == "json" {
		review_explain_json(findings, head, options.explain)
	} else {
		review_explain(findings, head, options.explain)
	}
	if not explained.error.is_empty() {
		return ok(MapOutput(false, explained.error.clone()))
	}

	return ok(MapOutput(true, explained.text.clone()))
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

// What is wrong with options that `ms map --view inspect` does not take, or null.
fn inspect_problem(options MapOptions) String? {
	shown := "map --view inspect"
	if options.all or not options.explain.is_empty() or not options.effect.is_empty() {
		return f"--all, --explain, and --effect are valid only for ms map --view review, not ms {shown}; run 'ms help map' for its options"
	}
	if not options.format.is_empty() {
		return f"--format is valid only for ms map, not ms {shown}; run 'ms help map' for its options"
	}
	if (
		options.depth != 0
		or not options.entity.is_empty()
		or not options.diff.is_empty()
	) {
		return f"--view, --entity, --depth, and --diff are valid only for ms map, not ms {shown}; run 'ms help map' for its options"
	}

	return null
}

// What is wrong with the combination of options, as the C `ms map` words it, or null.
fn option_problem(options MapOptions) String? {
	if not options.view.is_empty() and not VIEWS.contains(options.view) {
		return f"unknown --view \"{options.view}\" for ms map; use overview, calls, effects, errors, modules, flow, scope, tasks, types, ownership"
	}
	if options.view == "inspect" { return inspect_problem(options) }

	review_formats := if options.view == "review" { ["markdown", "json"] } else { [] }
	if (
		not options.format.is_empty()
		and not ["text", "mermaid", "html"].contains(options.format)
		and not review_formats.contains(options.format)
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
	if not options.effect.is_empty() and options.diff.is_empty() {
		return "--effect needs --diff; it keeps the findings that reach or permit one effect, e.g. ms map ms.toml --view review --diff change.patch --effect std.net.*"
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
	options.view = if options.view.is_empty() {
		"calls"
	} else {
		canonical_view(options.view)
	}

	report := check_file_report(options.file, options.json, false)

	if report.code != 0 {
		if options.json { print(report.out.clone()) }
		void stderr().write(report.err.clone()).get()
		return ok(report.code)
	}

	manifest := options.file.ends_with("ms.toml")
	loaded := load_checked(options.file, true)

	if loaded.is_error() {
		say(f"ms map: {loaded.err().message}")
		return ok(1)
	}

	project := loaded.get().clone()
	root := if manifest {
		dirname(canonicalize(options.file.clone())?)
	} else {
		working_directory()?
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
		review_text(options, model, outcome)?
	} else if options.view == "inspect" {
		MapOutput(
			true,
			inspect_document(
				project.graph.clone(),
				project.hir.clone(),
				model,
				root,
			)?,
		)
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
				help: "text (default), mermaid or html; markdown or json with --view review",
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
		args: [Arg("file", help: "The .ms file or ms.toml")],
		run: options => run_map(options),
	)
}
