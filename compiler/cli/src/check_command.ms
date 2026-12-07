// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// `ms1 check [--only types|lint|fmt] [--json] [--deny-warnings] [target...]`. Without `--only` one target runs the types
// and fmt steps and reports them together, as src/cli/check_command.c does. Not yet
// wired: the lint step,
// `--fix`, `--std`, `--syntax` and `--each`.
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	JsonValue from "@std/data/json.ms",
	stderr, stdout from "@std/io/io.ms",
	working_directory from "@std/os/env.ms",
	process_info, run from "@std/os/process.ms",

	CheckedInput,
	check_file_report,
	check_file_report_shown,
	check_input,
	render_input from "./check_file.ms",
	select_check_inputs from "./check_selection.ms",
	known from "./flags.ms",
	display_of, fmt_outcomes from "./fmt_command.ms",
	FixRun, apply_fixes, lint_checked, lint_run, lint_syntax from "./lint_command.ms",
	CheckDocument,
	EachDocument,
	EachResult,
	StepDocument,
	nested from "./report_json.ms",
	nested_projects_hint from "@project/discover.ms",
	fmt_document from "@tooling/fmt_report.ms",
	render from "@tooling/json_document.ms",
)

type CheckOptions {
	only String
	json, with_text, each, std, fix, syntax, deny_warnings Bool
	test Bool
	targets List[String]
}

// One step of the combined run.
type Step {
	name, status String
	code Int
	// The step's own JSON document and the lines naming what failed.
	document String
	lines List[String]
	// Lint warnings, which pass unless they are denied.
	warnings Int = 0
	// Why a skipped step did not run.
	reason String = ""
}

fn passed(code Int) String => if code == 0 { "passed" } else { "failed" }

fn types_step(input CheckedInput) Step {
	report := render_input(input, true, false)
	cwd := working_directory().get_or("")
	shown := report.lines.map(line => display_of(line, cwd))
	return Step("types", passed(report.code), report.code, report.out.clone(), shown)
}

fn fmt_step(target String) Step! {
	outcomes := fmt_outcomes([target.clone()], true, false)?
	var code = 0
	var lines = List[String]()

	for outcome in outcomes {
		if outcome.console.is_empty() { continue }

		code = 1

		prefix := f"{outcome.display}:"
		lines.append(
			if outcome.console.starts_with(prefix) {
				outcome.console.clone()
			} else {
				f"{prefix}1:1: {outcome.console}"
			}
		)
	}

	return ok(Step("fmt", passed(code), code, render(fmt_document(outcomes)), lines))
}

fn lint_step(inputs List[CheckedInput], skipped, deny Bool) Step {
	if skipped { return Step("lint", "skipped", 0, "", [], 0, "types failed") }

	found := lint_checked(inputs, true, deny)
	return Step(
		"lint",
		passed(found.code),
		found.code,
		found.document.clone(),
		found.lines.clone(),
		found.warnings,
	)
}

fn step_document(step Step) StepDocument {
	return StepDocument(
		step.name.clone(),
		step.status.clone(),
		step.code,
		0,
		nested(step.document),
		if step.reason.is_empty() { null } else { step.reason.clone() },
	)
}

fn say(text String) Void {
	void stderr().write(f"{text}\n").get()
}

// The test step: this executable's `test --json`, run only when the types step passed.
fn test_step(target String, skipped Bool) Step {
	if skipped { return Step("test", "skipped", 0, "", [], 0, "types failed") }

	info := process_info().get()
	out := run(info.executable.clone(), ["test", "--json", target.clone()]).wait()
	if out.is_error() {
		return Step("test", "failed", 1, "", [out.err().message.clone()])
	}

	done := out.get()
	document := done.stdout.decode_utf8() or ""
	return Step("test", passed(done.exit_code), done.exit_code, document, [])
}

fn run_all(target String, json, with_test, deny Bool) Int! {
	// One load and check of the input serves the types and lint steps.
	inputs := [check_input(target, false)]
	types := types_step(inputs[0])
	fmt := fmt_step(target)?
	lint := lint_step(inputs, types.code != 0, deny)
	var steps = [types, fmt, lint]
	if with_test {
		steps.append(test_step(target, steps[0].code != 0))
	}

	failed := steps.any(step => step.code != 0)

	if json {
		print(
			render(
				CheckDocument(
					1,
					target.clone(),
					not failed,
					steps.map(step_document),
				)
			)
		)
		return ok(if failed { 1 } else { 0 })
	}

	for step in steps {
		if step.code != 0 or step.warnings == 0 { continue }

		for line in step.lines { say(f"  {line}") }
		say("lint warnings do not fail ms check; pass --deny-warnings to fail on them")
	}

	for step in steps {
		if step.code == 0 { continue }

		for line in step.lines { say(f"  {line}") }

		again := if step.name == "fmt" {
			f"ms fmt --check {target}"
		} else {
			f"ms check --only {step.name} {target}"
		}
		say(
			f"{step.name} failed; run {again} for details (or ms check {target} --json for every step)"
		)
	}

	for step in steps {
		print(f"{step.name}{" ".repeat(7 - step.name.length())}{step.status}")
	}
	return ok(if failed { 1 } else { 0 })
}

// `--each`: every input as its own result, from one run.
fn run_each(options CheckOptions, targets List[String]) Int! {
	var results = List[EachResult]()

	for target in targets {
		report := check_file_report(target, true, true)
		results.append(
			EachResult(
				target.clone(),
				report.code,
				nested(report.out) or JsonValue.Null,
				report.err.clone(),
			)
		)
	}

	print(render(EachDocument(results)))
	return ok(0)
}

// `--only lint`: lint after a clean check, with `--fix` rounds until no fix applies.
fn run_lint(options CheckOptions, targets List[String], relative Bool) Int! {
	var found = lint_run(targets, options.json, options.deny_warnings, relative)
	var fixed = FixRun(0)
	var history = Map[String, List[String]]()

	if options.fix {
		for _pass in 0..64 {
			if found.fixes.is_empty() { break }
			if apply_fixes(found.fixes.clone(), fixed, history) == 0 { break }

			found = lint_run(targets, options.json, options.deny_warnings, relative)
		}
	}

	var code = found.code

	if options.json {
		print(found.document.clone())
	} else {
		void stderr().write(found.err.clone()).get()
	}

	for problem in fixed.problems {
		code = 1
		say(f"{problem}")
	}

	if fixed.applied > 0 {
		fix_noun := if fixed.applied == 1 { "fix" } else { "fixes" }
		file_noun := if fixed.edited.length() == 1 { "file" } else { "files" }
		say(
			f"ms: applied {fixed.applied} {fix_noun} in {fixed.edited.length()} {file_noun}"
		)
	}

	return ok(code)
}

// `--only lint --syntax`: the parse-only rules over the targets as given.
fn run_syntax(options CheckOptions, targets List[String]) Int! {
	found := lint_syntax(targets, options.json, options.deny_warnings)
	if options.json { print(found.document.clone()) }
	void stderr().write(found.err.clone()).get()
	return ok(found.code)
}

fn run_only(options CheckOptions, targets List[String]) Int! {
	if options.syntax { return run_syntax(options, targets) }

	if options.each {
		if (options.only != "types" or not (options.json and options.with_text)) {
			say(
				"--each requires --only types --json --with-text without --fix; use ms check a.ms b.ms --only types --json --with-text --each"
			)
			return ok(2)
		}

		return run_each(options, targets)
	}

	selection := select_check_inputs(targets)
	var code = 0

	for problem in selection.problems {
		code = 1
		void stderr().write(f"{problem}\n").get()
	}

	if selection.inputs.is_empty() and selection.problems.is_empty() {
		hint := if targets.length() == 1 { nested_projects_hint(targets[0]) } else { "" }
		say(
			f"ms check --only {options.only}: no .ms files found in {targets.join(", ")}{hint}"
		)
		return ok(1)
	}

	if options.only == "lint" {
		lint_code := run_lint(options, selection.inputs, selection.collection)?
		return ok(if code != 0 { code } else { lint_code })
	}

	cwd := working_directory().get_or("")
	shown_from := if selection.collection { cwd } else { "" }

	for target in selection.inputs {
		if options.only == "fmt" {
			outcomes := fmt_outcomes([target.clone()], true, false)?
			if options.json {
				print(render(fmt_document(outcomes)))
			}

			for outcome in outcomes {
				if outcome.console.is_empty() { continue }

				code = 1
				if not options.json { say(outcome.console) }
			}

			continue
		}

		report := check_file_report_shown(
			target,
			options.json,
			options.with_text,
			options.std,
			shown_from,
		)

		if options.json {
			print(report.out.clone())
		} else if not report.out.is_empty() {
			void (stdout().write(report.out.clone()).get())
		}

		if not report.err.is_empty() {
			void stderr().write(report.err.clone()).get()
		}
		if report.code != 0 { code = report.code }
	}

	return ok(code)
}

// Every flag of `ms check`, declared once; each step's command below takes a subset.
fn check_flags() List[Flag] {
	return [
		Flag(
			"json",
			FlagKind.Bool,
			help: "Emit versioned JSON instead of terminal messages",
		),
		Flag(
			"with-text",
			FlagKind.Bool,
			help: "With --only types --json, also carry the terminal output as text",
		),
		Flag(
			"std",
			FlagKind.Bool,
			help: "With --only types, check every bundled standard-library body",
		),
		Flag(
			"each",
			FlagKind.Bool,
			help: "With --json --with-text, report every input as its own result",
		),
		Flag(
			"test",
			FlagKind.Bool,
			help: "Also run the tests once the checks pass",
		),
		Flag(
			"fix",
			FlagKind.Bool,
			help: "With --only lint, apply the fixes the checker and lint rules offer",
		),
		Flag(
			"syntax",
			FlagKind.Bool,
			help: "With --only lint, run only the rules that need a parse, on each file and the code fences of a .md file",
		),
		Flag(
			"deny-warnings",
			FlagKind.Bool,
			help: "Treat lint warnings as errors (CI)",
		),
	]
}

// A step of `ms check` as a command: the flags it accepts, taken from `check_flags`.
fn step_command(name String, accepts List[String]) Command {
	return Command(
		name: name.clone(),
		flags: check_flags().filter(flag => accepts.contains(flag.name)),
	)
}

// The combined run takes no extra options, and `--only fmt` hands the rest to `ms fmt`,
// which has none of them.
fn step_of(only String) Command {
	if only == "types" {
		return step_command(
			"types",
			["json", "with-text", "std", "each", "fix", "deny-warnings"],
		)
	}
	if only == "lint" {
		return step_command("lint", ["json", "each", "fix", "syntax", "deny-warnings"])
	}
	if only == "fmt" { return step_command("fmt", ["json", "deny-warnings"]) }

	return step_command("check", ["json", "test", "deny-warnings"])
}

// The flags the command line used, as the long names `check_flags` declares.
fn given_flags(options CheckOptions) List[String] {
	var given = List[String]()
	if options.fix {
		given.append("fix")
	}
	if options.std {
		given.append("std")
	}
	if options.each {
		given.append("each")
	}
	if options.syntax { given.append("syntax") }
	if options.with_text {
		given.append("with-text")
	}
	if options.test { given.append("test") }
	return given
}

// What `--with-text` and `--std` need to be used: the step that takes them and how the
// command line spells it.
fn needs_hint(flag String) String {
	if flag == "with-text" { return "--json --with-text" }
	return f"--{flag}"
}

// The usage error for a flag the chosen step does not take, as the C `ms check` words
// it.
fn refusal(only, flag String) String {
	if flag == "syntax" {
		return "--syntax needs --only lint; use ms check <file> --only lint --syntax"
	}
	if only.is_empty() {
		return f"unknown option --{flag} for ms check; run 'ms help check'"
	}
	if only == "fmt" {
		return f"unknown option --{flag} for ms fmt; run 'ms help fmt' for its options"
	}
	if known(step_of("types"), f"--{flag}") {
		return f"--{flag} needs --only types; use ms check <file> --only types {needs_hint(flag)}"
	}

	return f"unknown option --{flag} for ms check --only {only}; run 'ms help check' for its options (put -- before a file name that starts with '-')"
}

// The first flag the chosen step does not take, `--test` first as C reports it.
fn flag_problem(options CheckOptions) String? {
	step := step_of(options.only)
	given := given_flags(options)
	ordered := if options.only.is_empty() or options.only == "fmt" {
		given
	} else {
		given.filter(flag => flag == "test").concat(
			given.filter(flag => flag != "test")
		)
	}
	for flag in ordered {
		if not known(step, f"--{flag}") {
			return refusal(options.only, flag)
		}
	}
	if options.with_text and not options.json {
		return "ms check: --with-text requires --json"
	}
	if options.syntax and (options.fix or options.each) {
		return "--syntax cannot be combined with --fix or --watch; use ms check <file> --only lint --syntax"
	}

	return null
}

fn run_check(options CheckOptions) Int! {
	problem := flag_problem(options)

	if problem != null {
		say(problem)
		return ok(2)
	}

	return check_once(options)
}

fn check_once(options CheckOptions) Int! {
	var targets = options.targets.clone()
	if targets.is_empty() { targets.append("ms.toml") }

	if options.only.is_empty() {
		if targets.length() > 1 {
			say("ms check takes one target; pass a .ms file, directory, or ms.toml")
			return ok(2)
		}

		return run_all(
			targets[0].clone(),
			options.json,
			options.test,
			options.deny_warnings,
		)
	}

	return run_only(options, targets)
}

export fn check_command() Command {
	return command[CheckOptions](
		name: "check",
		about: "Check a program without running it: types, fmt and lint",
		flags: [
			Flag(
				"only",
				default: "",
				help: "Run one step: types, lint or fmt",
				choices: ["", "types", "lint", "fmt"],
			)
		].concat(check_flags()),
		args: [
			Arg(
				"targets",
				help: "The .ms file, directory or ms.toml (default ms.toml)",
				required: false,
				rest: true,
			)
		],
		run: options => run_check(options),
	)
}
