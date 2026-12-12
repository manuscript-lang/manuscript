// ms: allow_effect std.system.read
// ms: allow_effect std.env.read
// ms: allow_effect std.console.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// `ms1 fmt <file.ms|directory|ms.toml>... [--check [--json]]`: formats files in place or reports the ones that
// differ. Parity with src/cli/fmt_command.c, with `--drop-labels`.
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr from "@std/io/io.ms",
	canonicalize, exists, read_file, stat, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",

	check_project_hir from "@hir/check_project.ms",
	discover_files, nested_projects_hint from "@project/discover.ms",
	load_project from "@project/loader.ms",
	Manifest, load_manifest from "@project/manifest.ms",
	plain_entry from "@tooling/diag_fmt.ms",
	format_source from "@tooling/fmt.ms",
	drop_redundant_labels, format_drop_labels_error from "@tooling/fmt_labels.ms",
	FmtFileOutcome, fmt_document, format_file_outcome from "@tooling/fmt_report.ms",
	JsonEntry, render from "@tooling/json_document.ms",
)

type FmtOptions {
	check, json, drop_labels Bool
	targets List[String]
}

// A path as the report shows it: relative to the working directory when it is below it.
export fn display_of(path, cwd &String) String {
	prefix := f"{cwd}/"
	if path.starts_with(prefix) {
		return path.slice(prefix.length(), path.length())
	}

	return path.clone()
}

fn not_found(target &String) Error {
	return Error(
		f"file not found: {target}; check the path and run from the directory that contains it"
	)
}

// The manifests a target stands for: the members of a workspace root (a manifest with
// `[workspace]` and no `[project]` name), else the target's own manifest; null when the
// target is not a manifest or a project directory.
export fn manifests_of(target &String, directory Bool) List[Manifest]! {
	manifest := if directory {
		lexical_path(target.clone()).join(["ms.toml"]).text
	} else {
		target.clone()
	}
	var found = List[Manifest]()
	if not manifest.ends_with("ms.toml") or not exists(manifest).get_or(false) {
		return ok(found)
	}

	loaded := load_manifest(manifest)?

	if not (loaded.is_workspace and loaded.name.is_empty()) {
		found.append(loaded)
		return ok(found)
	}

	for member in loaded.workspace_members {
		found.extend(manifests_of(member, false)?)
	}
	return ok(found)
}

// The `.ms` files one target names, as absolute paths, or why it names none.
fn target_files(target &String) List[String]! {
	info := stat(target).map_error(cause => not_found(target))?
	var found = List[String]()

	if not info.is_directory() and not target.ends_with("ms.toml") {
		found.append(canonicalize(target).get_or(target.clone()))
		return ok(found)
	}

	manifests := manifests_of(target, info.is_directory())?

	if manifests.is_empty() {
		root := canonicalize(target)?
		return discover_files(root, root, true)
	}

	for manifest in manifests {
		source := lexical_path(
			lexical_path(manifest.root_dir.clone()).join(
				[manifest.source.clone()]
			).text
		).normalize().text
		found.extend(discover_files(manifest.root_dir, source, true)?)

		entry := lexical_path(
			lexical_path(manifest.root_dir.clone()).join(
				[manifest.entry.clone()]
			).text
		).normalize().text
		if exists(entry).get_or(false) {
			found.append(canonicalize(entry).get_or(entry))
		}
	}

	return ok(found)
}

fn unreadable(message, path &String) JsonEntry {
	return plain_entry("MSF002", "format", message, path)
}

fn failed(display, message &String) FmtFileOutcome {
	return FmtFileOutcome(
		display.clone(), "error", true, message.clone(), unreadable(message, display)
	)
}

// The source with its redundant argument labels dropped, or the message saying why that
// needs checked source.
fn dropped_labels(path, display, source &String) String! {
	graph := load_project(path)
	if graph.is_error() { return error(Error(f"{display}: {graph.err().message}")) }

	hir := check_project_hir(graph.get())
	if not hir.diags.is_empty() {
		return error(Error(format_drop_labels_error(display, source, hir.diags)))
	}

	return ok(drop_redundant_labels(hir, source))
}

fn fmt_one(path, display &String, check, drop_labels Bool) FmtFileOutcome {
	raw := read_file(path).wait()
	if raw.is_error() { return failed(display, f"ms fmt: cannot read {display}") }

	source := raw.get().decode_utf8() or ""
	var input = source.clone()
	var problem String? = null

	if drop_labels {
		dropped := dropped_labels(path, display, source)

		if dropped.is_error() { problem = dropped.err().message.clone() } else { input = dropped.get() }
	}

	outcome := format_file_outcome(
		display, source, check, if drop_labels { input } else { null }, problem
	)
	if outcome.status != "formatted" { return outcome }

	written := write_file(path, format_source(input).text, replace: true).wait()
	if written.is_error() { return failed(display, f"ms fmt: cannot write {display}") }

	return outcome
}

// A usage error: the message on stderr and status 2, as the C `ms fmt` reports it.
fn usage(message &String) Int! {
	void stderr().write(f"{message}\n").get()
	return ok(2)
}

// Formats, or with `check` only inspects, the files the targets name; one outcome per
// file, and one per target that names none.
export fn fmt_outcomes(
	targets &List[String], check, drop_labels Bool
) List[FmtFileOutcome]! {
	cwd := working_directory()?
	var seen = Set[String]()
	var outcomes = List[FmtFileOutcome]()

	for target in targets.sorted() {
		files := target_files(target)

		if files.is_error() {
			message := files.err().message.clone()
			outcomes.append(FmtFileOutcome(
				target.clone(), "error", false, message.clone(),
				unreadable(message, target)
			))
			continue
		}

		for path in files.get() {
			if seen.contains(path) { continue }

			seen.add(path.clone())
			outcomes.append(fmt_one(path, display_of(path, cwd), check, drop_labels))
		}
	}

	return ok(outcomes)
}

fn run_fmt(options &FmtOptions) Int! {
	var targets = options.targets.clone()
	if targets.is_empty() and exists("ms.toml").get_or(false) {
		targets.append("ms.toml")
	}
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

	outcomes := fmt_outcomes(targets, options.check, options.drop_labels)?
	var status = 0

	if outcomes.is_empty() and not options.json {
		hint := if targets.length() == 1 { nested_projects_hint(targets[0]) } else { "" }
		void (
			stderr()
			.write(
				f"ms fmt: no .ms files found in {targets.join(", ")}{hint}\n"
			)
			.get()
		)
		return ok(1)
	}

	for outcome in outcomes {
		if outcome.console.is_empty() { continue }

		status = 1
		if not options.json {
			void stderr().write(f"{outcome.console}\n").get()
		}
	}

	if options.json {
		print(render(fmt_document(outcomes)))
	}
	return ok(status)
}

export fn fmt_command() Command {
	return command[FmtOptions](
		name: "fmt",
		about: "Format source files in place",
		flags: [
			Flag(
				"check", FlagKind.Bool,
				help: "Leave files unchanged; report every unformatted file and exit 1"
			),
			Flag(
				"json", FlagKind.Bool,
				help: "Emit versioned file statuses and diagnostics; requires --check"
			),
			Flag(
				"drop-labels",
				FlagKind.Bool,
				help: "Also remove redundant argument labels such as key: key; needs source that checks",
			),
		],
		args: [Arg(
			"targets", help: "Files, directories or ms.toml (default: ms.toml here)",
			required: false, rest: true
		)],
		run: options => run_fmt(options),
	)
}
