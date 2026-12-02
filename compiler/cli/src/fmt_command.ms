// ms: allow_effect std.env.read
// ms: allow_effect std.console.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// `ms1 fmt <file.ms|directory|ms.toml>... [--check [--json]]`: formats files in place or reports the ones that
// differ. Parity with src/cli/fmt_command.c, except `--drop-labels` and workspace
// roots, which are not wired yet.
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	exists, read_file, stat, write_file from "@std/os/fs.ms",
	host_tree, walk from "@std/os/tree.ms",

	load_project_with_tests from "@project/loader.ms",
	render_json_plain_diag from "@tooling/diag_fmt.ms",
	format_source from "@tooling/fmt.ms",
	FmtFileOutcome, format_file_outcome, render_fmt_json from "@tooling/fmt_report.ms",
)

type FmtOptions {
	check, json Bool
	targets List[String]
}

// Directories `ms fmt` never descends into: hidden, vendored or installed code.
fn skipped(relative String) Bool {
	for part in relative.split("/") {
		if part.starts_with(
			"."
		) or part == "vendor" or part == "node_modules" { return true }
	}
	return false
}

// The `.ms` files one target names, or why it names none.
fn target_files(target String) List[String]! {
	info := stat(target).map_error(
		cause => Error(
			f"file not found: {target}; check the path and run from the directory that contains it"
		)
	)?
	var found = List[String]()

	if info.is_directory() {
		for entry in walk(host_tree(target))? {
			if (
				not entry.directory
				and entry.path.ends_with(".ms")
				and not skipped(entry.path)
			) {
				found.append(f"{target}/{entry.path}")
			}
		}
		return ok(found)
	}

	if not target.ends_with("ms.toml") {
		found.append(target.clone())
		return ok(found)
	}

	graph := load_project_with_tests(target)?
	for module in graph.modules {
		if not module.is_stdlib { found.append(module.path.clone()) }
	}
	return ok(found)
}

fn unreadable(message, path String) String {
	return render_json_plain_diag("MSF002", "format", message, path)
}

fn fmt_one(path String, check Bool) FmtFileOutcome {
	raw := read_file(path).wait()

	if raw.is_error() {
		message := f"ms fmt: cannot read {path}"
		return FmtFileOutcome(
			path.clone(),
			"error",
			true,
			unreadable(message, path),
			message,
		)
	}

	source := raw.get().decode_utf8() or ""
	outcome := format_file_outcome(path, source, check, null, null)
	if outcome.status != "formatted" { return outcome }

	text := format_source(source).text
	written := write_file(path, text, replace: true).wait()

	if written.is_error() {
		message := f"ms fmt: cannot write {path}"
		return FmtFileOutcome(
			path.clone(),
			"error",
			true,
			unreadable(message, path),
			message,
		)
	}

	return outcome
}

// A usage error: the message on stderr and status 2, as the C `ms fmt` reports it.
fn usage(message String) Int! {
	void stderr().write(f"{message}\n").get()
	return ok(2)
}

fn run_fmt(options FmtOptions) Int! {
	var targets = options.targets.clone()
	if targets.is_empty() and exists("ms.toml").get_or(
		false
	) { targets.append("ms.toml") }
	if targets.is_empty() {
		return usage(
			"ms fmt: missing a target; pass .ms files, directories, or ms.toml"
		)
	}
	if options.json and not options.check {
		return usage(
			"--json requires ms fmt --check; remove --json to format files in place"
		)
	}

	var seen = Set[String]()
	var outcomes = List[FmtFileOutcome]()
	var status = 0

	for target in targets.sorted() {
		files := target_files(target)

		if files.is_error() {
			message := files.err().message.clone()
			outcomes.append(
				FmtFileOutcome(
					target.clone(),
					"error",
					false,
					unreadable(message, target),
					message,
				)
			)
			continue
		}

		for path in files.get() {
			if seen.contains(path) { continue }

			seen.add(path.clone())
			outcomes.append(fmt_one(path, options.check))
		}
	}

	for outcome in outcomes {
		if outcome.console.is_empty() { continue }

		status = 1
		if not options.json {
			void stderr().write(f"{outcome.console}\n").get()
		}
	}

	if options.json {
		void stdout().write(render_fmt_json(outcomes)).get()
	}
	return ok(status)
}

export fn fmt_command() Command {
	return command[FmtOptions](
		name: "fmt",
		about: "Format source files in place",
		flags: [
			Flag(
				"check",
				FlagKind.Bool,
				help: "Leave files unchanged; report every unformatted file and exit 1",
			),
			Flag(
				"json",
				FlagKind.Bool,
				help: "Emit versioned file statuses and diagnostics; requires --check",
			),
		],
		args: [
			Arg(
				"targets",
				help: "Files, directories or ms.toml (default: ms.toml here)",
				required: false,
				rest: true,
			)
		],
		run: options => run_fmt(options),
	)
}
