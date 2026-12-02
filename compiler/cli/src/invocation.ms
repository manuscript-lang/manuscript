// What a command that takes a file does with its first argument before running
// (src/cli/invocation_rules.c): a missing file names ./ms.toml, a directory stands for
// its manifest, and an empty or option-like file is a usage error.
import (
	FileKind, exists, stat from "@std/os/fs.ms",

	help_page_text from "./help_command.ms",
)

// Commands that take a file argument.
FILE_COMMANDS := ["build", "run", "test", "map"]
// Options that consume the next argument as their value.
VALUE_OPTIONS := [
	"-o", "--output", "--out-dir", "--build-type", "--timeout", "--filter", "--test",
	"--bench", "--match", "--exclude", "--repeat", "--shuffle", "--runs", "--seed",
	"--fuzz", "--time", "--samples", "--iterations", "--baseline", "--fail-over",
	"--format", "--view", "--entity", "--depth", "--diff", "--top", "--link",
	"--explain", "--effect", "--limit"
]

// The manifest of directory `path`, written as it was named.
fn manifest_of(path String) String {
	return if path.ends_with(
		"/"
	) { f"{path}ms.toml" } else { f"{path}/ms.toml" }
}

fn needs_default(args List[String]) Bool {
	return args.is_empty() or args[0].starts_with("-")
}

// The arguments with the file first: the first argument that is not an option or its
// value, or ./ms.toml when there is none and it exists.
// ms: allow_effect std.fs.read
fn with_default_target(args List[String]) List[String] {
	var first = -1
	var at = 0

	while at < args.length() and first < 0 {
		arg := args[at]
		if arg == "--" { break }

		if arg.starts_with("-") {
			at += if VALUE_OPTIONS.contains(arg) { 2 } else { 1 }
			continue
		}

		first = at
	}

	var out = List[String]()

	if first >= 0 {
		out.append(args[first].clone())
	} else if exists("ms.toml").get_or(false) {
		out.append("ms.toml")
	}

	for index in 0..args.length() {
		if index != first { out.append(args[index].clone()) }
	}
	return out
}

// ms: allow_effect std.fs.read
fn is_directory(path String) Bool {
	info := stat(path)
	if info.is_error() { return false }

	return info.get().kind == FileKind.Directory
}

// `ms check` takes its target as given, except that a directory stands for its manifest
// and an empty target is refused.
// ms: allow_effect std.fs.read
fn resolve_check_target(all List[String]) List[String]! {
	var at = 1

	while at < all.length() {
		arg := all[at]
		if arg == "--" { break }
		if not arg.starts_with("-") {
			return resolve_check_target_at(all, at)
		}

		at += if VALUE_OPTIONS.contains(
			arg
		) or arg == "--only" { 2 } else { 1 }
	}

	return ok(all.clone())
}

// ms: allow_effect std.fs.read
fn resolve_check_target_at(all List[String], at Int) List[String]! {
	target := all[at]
	if target.is_empty() {
		return error(
			Error(
				"ms check: the target is empty; pass a .ms file, directory, or ms.toml"
			)
		)
	}
	if not is_directory(target) { return ok(all.clone()) }

	manifest := manifest_of(target)
	if not exists(manifest).get_or(false) {
		return error(
			Error(
				f"ms check: {target} is a directory without an ms.toml; pass a .ms file or a project ms.toml, e.g. ms check ms.toml"
			)
		)
	}

	var out = all.clone()
	out[at] = manifest
	return ok(out)
}

// The command line `all` with the file resolved, or the usage error to print.
// ms: allow_effect std.fs.read
export fn resolve_invocation(all List[String]) List[String]! {
	if not all.is_empty() and all[0] == "check" { return resolve_check_target(all) }
	if all.is_empty() or not FILE_COMMANDS.contains(all[0]) { return ok(all.clone()) }

	command := all[0].clone()
	args := all.slice(1, all.length()).get().clone()
	resolved := if needs_default(args) { with_default_target(args) } else { args.clone() }

	if resolved.is_empty() {
		page := help_page_text(command)
		return error(
			Error(
				f"ms {command}: missing the file argument; pass a .ms file or a project ms.toml, e.g. ms {command} ms.toml\n\n{page}"
			)
		)
	}

	file := resolved[0]
	if file.is_empty() {
		return error(
			Error(
				f"ms {command}: the file argument is empty; pass a .ms file, directory, or ms.toml"
			)
		)
	}
	if file.starts_with("-") and file != "--" {
		return error(
			Error(
				f"unknown option {file} for ms {command}; run 'ms help {command}' for its options (put the file first, then options; with no file, ms uses ./ms.toml, which does not exist here, so pass a .ms file or a project ms.toml)"
			)
		)
	}

	if not is_directory(file) {
		var plain = [command]
		plain.extend(resolved.clone())
		return ok(plain)
	}

	manifest := manifest_of(file)
	if not exists(manifest).get_or(false) {
		return error(
			Error(
				f"ms {command}: {file} is a directory without an ms.toml; pass a .ms file or a project ms.toml, e.g. ms {command} ms.toml"
			)
		)
	}

	var out = [command]
	out.extend(resolved.clone())
	out[1] = manifest
	return ok(out)
}
