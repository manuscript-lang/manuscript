// ms: allow_effect std.clock.sleep
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run

// `ms1 check [--only types|lint|fmt] [--json] [--deny-warnings] [target...]`. Without `--only` one target runs the types
// and fmt steps and reports them together, as src/cli/check_command.c does. Not yet
// wired: the lint step,
// `--watch`, `--fix`, `--std`, `--syntax` and `--each`.
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	working_directory from "@std/os/env.ms",
	process_info, run from "@std/os/process.ms",

	check_file_report, check_file_report_std, json_escape from "./check_file.ms",
	display_of, fmt_outcomes from "./fmt_command.ms",
	FixRun, apply_fixes, lint_run from "./lint_command.ms",
	watch_loop from "./watch.ms",
	render_fmt_json from "@tooling/fmt_report.ms",
)

type CheckOptions {
	only String
	json, with_text, watch, each, std, fix, deny_warnings Bool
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

// `text` with every line after the first indented by `pad`, to nest one JSON document in another.
fn indented(text, pad String) String {
	return text.trim_end().split("\n").join(f"\n{pad}")
}

fn types_step(target String) Step {
	report := check_file_report(target, true, false)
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

	return ok(Step("fmt", passed(code), code, render_fmt_json(outcomes), lines))
}

fn lint_step(target String, skipped, deny Bool) Step {
	if skipped { return Step("lint", "skipped", 0, "", [], 0, "types failed") }

	found := lint_run([target.clone()], true, deny)
	return Step(
		"lint",
		passed(found.code),
		found.code,
		found.document.clone(),
		found.lines.clone(),
		found.warnings,
	)
}

fn step_json(step Step) String {
	result := if step.document.is_empty() {
		""
	} else {
		f",\n      \"result\": {indented(step.document, "      ")}"
	}
	why := if step.reason.is_empty() {
		""
	} else {
		f",\n      \"reason\": \"{step.reason}\""
	}
	return f"    \{\n      \"name\": \"{step.name}\",\n      \"status\": \"{step.status}\",\n      \"exit_code\": {step.code},\n      \"duration_ns\": 0{result}{why}\n    \}"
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
	types := types_step(target)
	fmt := fmt_step(target)?
	lint := lint_step(target, types.code != 0, deny)
	var steps = [types, fmt, lint]
	if with_test {
		steps.append(test_step(target, steps[0].code != 0))
	}

	failed := steps.any(step => step.code != 0)

	if json {
		body := steps.map(step_json).join(",\n")
		print(
			f"\{\n  \"format\": 1,\n  \"target\": \"{target}\",\n  \"ok\": {not failed},\n  \"steps\": [\n{body}\n  ]\n\}"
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
	var code = 0
	var results = List[String]()

	for target in targets {
		report := check_file_report(target, true, true)
		if report.code != 0 { code = report.code }
		results.append(
			f"    \{\n      \"target\": \"{json_escape(target)}\",\n      \"exit_code\": {report.code},\n      \"document\": {indented(report.out, "      ")},\n      \"stderr\": \"{json_escape(report.err)}\"\n    \}"
		)
	}

	say(f"\{\n  \"results\": [\n{results.join(",\n")}\n  ]\n\}")
	return ok(code)
}

// `--only lint`: lint after a clean check, with `--fix` rounds until no fix applies.
fn run_lint(options CheckOptions, targets List[String]) Int! {
	var found = lint_run(targets, options.json, options.deny_warnings)
	var fixed = FixRun(0)
	var history = Map[String, List[String]]()

	if options.fix {
		for _pass in 0..64 {
			if found.fixes.is_empty() { break }
			if apply_fixes(found.fixes.clone(), fixed, history) == 0 { break }

			found = lint_run(targets, options.json, options.deny_warnings)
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

fn run_only(options CheckOptions, targets List[String]) Int! {
	if options.each {
		if (
			options.only != "types"
			or not (options.json and options.with_text)
			or options.watch
		) {
			say(
				"--each requires --only types --json --with-text without --watch or --fix; use ms check a.ms b.ms --only types --json --with-text --each"
			)
			return ok(2)
		}

		return run_each(options, targets)
	}

	if options.only == "lint" { return run_lint(options, targets) }

	var code = 0

	for target in targets {
		if options.only == "fmt" {
			outcomes := fmt_outcomes([target.clone()], true, false)?
			if options.json {
				void stdout().write(render_fmt_json(outcomes)).get()
			}

			for outcome in outcomes {
				if outcome.console.is_empty() { continue }

				code = 1
				if not options.json { say(outcome.console) }
			}

			continue
		}

		report := check_file_report_std(
			target,
			options.json,
			options.with_text,
			options.std,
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

fn run_check(options CheckOptions) Int! {
	if not options.watch { return check_once(options) }

	if options.json {
		say("ms check: --watch does not take --json")
		return ok(2)
	}

	target := if options.targets.is_empty() { "ms.toml" } else { options.targets[0].clone() }
	again := options.clone()
	watch_loop(target, () => void check_once(again))
	return ok(0)
}

fn check_once(options CheckOptions) Int! {
	var targets = options.targets.clone()
	if targets.is_empty() { targets.append("ms.toml") }

	if options.only.is_empty() {
		if targets.length() > 1 {
			say("ms check takes one target; pass a .ms file, directory, or ms.toml")
			return ok(2)
		}

		if options.with_text {
			say("ms check: --with-text needs --only types")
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
			),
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
				"watch",
				FlagKind.Bool,
				help: "Recheck after each saved change to an input or loaded module (no --json)",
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
				"deny-warnings",
				FlagKind.Bool,
				help: "Treat lint warnings as errors (CI)",
			),
		],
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
