// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read

// The lint pass of `ms1 check`: the findings of every user module of an input that
// checks, as text or format-1 JSON, and `--fix` rounds over the edits the checker and
// the lint rules offer (src/cli/check_command.c).
import (
	read_file, write_file from "@std/os/fs.ms",
	working_directory from "@std/os/process.ms",

	CheckedInput, SourceFix, check_input, render_input from "./check_file.ms",
	display_of from "./fmt_command.ms",
	JsonDiag, diagnostics_document from "./report_json.ms",
	Package from "@project/attach.ms",
	lossy_utf8 from "@syntax/lex_helpers.ms",
	PrintableDiag,
	findings_document,
	offset_to_pos,
	plain_pos,
	render_findings_terminal from "@tooling/diag_fmt.ms",
	render from "@tooling/json_document.ms",
	lint_printable from "@tooling/lint.ms",
	lint_matches from "@tooling/lint_match.ms",
	lint_project from "@tooling/lint_project.ms",
)

// The rules that read the source text alone, whose columns count plain characters; the
// others read the checker's facts.
PLAIN_RULES := ["MSL001", "MSL002", "MSL133"]

// What one lint run produced.
export type LintRun {
	// 0, or 1 when an input failed to check, a finding is an error, or a warning is
	// denied.
	code Int
	// The text for stderr and the format-1 JSON document.
	err, document String
	// One `file:line:column: message` per finding, for the summary of `ms check`.
	lines List[String] = []
	// The count of warnings, which do not fail the run unless they are denied.
	warnings Int = 0
	fixes List[SourceFix] = []
}

// The outcome of the fix rounds.
export type FixRun {
	applied Int
	edited List[String] = []
	problems List[String] = []
}

fn fix_less(a, b &SourceFix) Int {
	if a.path != b.path {
		return a.path.compare(b.path)
	}
	if a.start != b.start { return if a.start < b.start { -1 } else { 1 } }
	if a.end != b.end { return if a.end < b.end { -1 } else { 1 } }

	return a.replacement.compare(b.replacement)
}

// What diagnostics call a file of a fetched package: `@<id>/<path below the package>`.
fn package_display(packages &List[Package], path &String) String? {
	for package in packages {
		if package.member or not path.starts_with(f"{package.root}/") { continue }

		relative := path.slice(package.root.length() + 1, path.length())
		return f"@{package.id}/{relative}"
	}

	return null
}

// One run over `targets`: the type errors of an input that does not check, else the
// lint findings of its user modules.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn lint_run(
	targets &List[String], json, deny_warnings Bool, relative Bool = false
) LintRun => lint_checked(
	targets.map(target => check_input(target, false)), json, deny_warnings, relative
)

// As `lint_run`, over inputs already checked, which `ms check` shares with its types
// step.
// With `relative`, the text names files relative to the working directory, as a
// collection of inputs does.
export fn lint_checked(
	inputs &List[CheckedInput], json, deny_warnings Bool, relative Bool = false
) LintRun {
	cwd := working_directory().get_or("")
	var diags = List[PrintableDiag]()
	var sources = Map[String, String]()
	var fixes = List[SourceFix]()
	var failed = List[String]()
	var failed_entries = List[JsonDiag]()
	var seen = List[String]()

	for input in inputs {
		report := render_input(input, json, false, if relative { cwd } else { "" })
		fixes.extend(report.fixes.clone())

		if report.code != 0 {
			failed.append(report.err.clone())
			failed_entries.extend(report.diagnostics.clone())
			continue
		}

		graph := input.graph
		hir := input.hir
		if graph == null or hir == null { continue }

		for found in lint_project(graph, hir, input.packages) {
			module := graph.modules[found.module]
			if seen.contains(module.path) { continue }

			seen.append(module.path.clone())

			package_name := package_display(input.packages, module.path)
			shown := package_name.clone() or display_of(module.path, cwd)
			sources.add(shown.clone(), module.source.clone())

			for finding in found.findings {
				var printable = lint_printable(shown, finding.clone())
				printable.semantic = not PLAIN_RULES.contains(finding.code)
				diags.append(printable)
				if finding.has_fix {
					fixes.append(SourceFix(
						module.path.clone(), finding.fix_start.to_int(),
						finding.fix_end.to_int(), finding.replacement.clone()
					))
				}
			}
		}
	}

	if not failed.is_empty() {
		document := render(diagnostics_document(failed_entries.clone()))
		return LintRun(1, failed.join(""), document, [], 0, fixes)
	}

	warnings := diags.filter(d => d.warning).length()
	errors := diags.length() - warnings
	lines := diags.map(
		d => f"{d.file}:{position_text(sources.get(d.file) or "", d)}: {d.message}"
	)
	json_text := render(findings_document(diags, sources))
	code := if errors > 0 or (deny_warnings and warnings > 0) { 1 } else { 0 }
	return LintRun(
		code,
		render_findings_terminal(
			if relative { "" } else { cwd }, diags, sources, deny_warnings
		),
		json_text,
		lines,
		warnings.to_int_wrapping(),
		fixes,
	)
}

// `--syntax`: the rules that need a parse and nothing else, over each file as given and
// the code fences of each Markdown one. Code that does not parse is skipped; the check
// owns it.
export fn lint_syntax(targets &List[String], json, deny_warnings Bool) LintRun {
	var diags = List[PrintableDiag]()
	var sources = Map[String, String]()
	var unread = ""

	for target in targets {
		read := read_file(target).wait()

		if read.is_error() {
			unread += f"{target}:1:1: resolution: cannot read the file\n"
			continue
		}

		source := lossy_utf8(read.get())
		sources.add(target.clone(), source.clone())
		for finding in lint_matches(target, source) {
			diags.append(lint_printable(target, finding.clone()))
		}
	}

	warnings := diags.filter(d => d.warning).length()
	errors := diags.length() - warnings
	code := if errors > 0 or not unread.is_empty() or (deny_warnings and warnings > 0) {
		1
	} else {
		0
	}
	return LintRun(
		code,
		if json {
			unread.clone()
		} else {
			unread + render_findings_terminal("", diags, sources, deny_warnings)
		},
		render(findings_document(diags, sources)),
		[],
		warnings.to_int_wrapping(),
	)
}

fn position_text(source &String, d &PrintableDiag) String {
	pos := if d.semantic {
		offset_to_pos(source, d.span.start)
	} else {
		plain_pos(source, d.span.start)
	}
	return f"{pos.line}:{pos.column}"
}

// Applies the fixes of every file that does not overlap, returning how many applied.
// `history` holds the texts each file has had, so two fixes that undo each other stop
// the rounds instead of looping.
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
export fn apply_fixes(
	all &List[SourceFix], var run &FixRun, var history &Map[String, List[String]]
) Int {
	var applied = 0
	paths := all.map(fix => fix.path.clone()).sorted((a, b) => a.compare(b))
	var previous = ""

	for path in paths {
		if path == previous { continue }

		previous = path.clone()

		fixes := all.filter(fix => fix.path == path).sorted((a, b) => fix_less(a, b))
		applied += fix_file(path, fixes, run, history)
	}

	run.applied += applied
	return applied
}

fn fix_file(
	path &String, fixes &List[SourceFix], var run &FixRun,
	var history &Map[String, List[String]]
) Int {
	raw := read_file(path.clone()).wait()

	if raw.is_error() {
		(
			run
			.problems
			.append(
				f"{path}: cannot read this file for --fix; check that it exists and is readable, then re-run the command"
			)
		)
		return 0
	}

	text := raw.get().decode_utf8() or ""
	var out = ""
	var at = 0
	var picked = 0
	var last_end = 0
	var previous = SourceFix("", -1, -1, "")

	for fix in fixes {
		if fix == previous { continue }

		previous = fix.clone()

		valid := fix.start <= fix.end and fix.end <= text.length().to_int_wrapping()
		if not valid or (picked > 0 and fix.start < last_end) { continue }

		out = f"{out}{text.slice(at.to_uint64_wrapping(), fix.start.to_uint64_wrapping())}{fix.replacement}"
		at = fix.end
		last_end = fix.end
		picked += 1
	}

	if picked == 0 { return 0 }

	result := f"{out}{text.slice(at.to_uint64_wrapping(), text.length())}"
	var seen = (history.get(path) or []).clone()
	if seen.is_empty() { seen.append(text.clone()) }

	if seen.contains(result) {
		(
			run
			.problems
			.append(
				f"{path}: --fix would return this file to an earlier state because two fixes undo each other; leaving it as it is, so report the pair as a bug and apply one of them by hand"
			)
		)
		return 0
	}

	written := write_file(path.clone(), result.clone(), true).wait()

	if written.is_error() {
		(
			run
			.problems
			.append(
				f"{path}: cannot write this file for --fix; check that it is writable, then re-run the command"
			)
		)
		return 0
	}

	seen.append(result)
	history.add(path.clone(), seen)
	if not run.edited.contains(path) { run.edited.append(path.clone()) }
	return picked
}
