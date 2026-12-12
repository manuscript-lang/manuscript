// What a command that takes a file does with its first argument before running
// (src/cli/invocation_rules.c): a missing file names ./ms.toml, a directory stands for
// its manifest, and an empty or option-like file is a usage error.
import (
	Command from "@std/cli/command.ms",
	FileKind, exists, stat from "@std/os/fs.ms",

	child_of, takes_file, takes_value from "./flags.ms",
	help_page_text from "./help_command.ms",
)

// The manifest of directory `path`, written as it was named.
fn manifest_of(path &String) String {
	return if path.ends_with("/") { f"{path}ms.toml" } else { f"{path}/ms.toml" }
}

fn needs_default(args &List[String]) Bool {
	return args.is_empty() or args[0].starts_with("-")
}

// The arguments with the file first: the first argument that is not an option or its
// value, or ./ms.toml when there is none and it exists.
// ms: allow_effect std.fs.read
fn with_default_target(command &Command, args &List[String]) List[String] {
	var first = -1
	var at = 0

	while at < args.length().to_int_wrapping() and first < 0 {
		arg := args[at]
		if arg == "--" { break }

		if arg.starts_with("-") {
			at += if takes_value(command, arg) { 2 } else { 1 }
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

	for index in 0..args.length().to_int_wrapping() {
		if index != first { out.append(args[index].clone()) }
	}
	return out
}

// ms: allow_effect std.fs.read
fn is_directory(path &String) Bool {
	info := stat(path)
	if info.is_error() { return false }

	return info.get().kind == FileKind.Directory
}

// `ms check` takes its target as given, except that a directory stands for its manifest
// and an empty target is refused.
// ms: allow_effect std.fs.read
fn resolve_check_target(command &Command, all &List[String]) List[String]! {
	var at = 1

	while at < all.length().to_int_wrapping() {
		arg := all[at]
		if arg == "--" { break }
		if not arg.starts_with("-") {
			return resolve_check_target_at(all, at)
		}

		at += if takes_value(command, arg) { 2 } else { 1 }
	}

	return ok(all.clone())
}

// ms: allow_effect std.fs.read
fn resolve_check_target_at(all &List[String], at Int) List[String]! {
	target := all[at]
	if target.is_empty() {
		return error(Error(
			"ms check: the target is empty; pass a .ms file, directory, or ms.toml"
		))
	}
	if not is_directory(target) or all.contains("--only") { return ok(all.clone()) }

	manifest := manifest_of(target)
	if not exists(manifest).get_or(false) {
		return error(Error(
			f"ms check: {target} is a directory without an ms.toml; pass a .ms file or a project ms.toml, e.g. ms check ms.toml"
		))
	}

	var out = all.clone()
	out[at.to_uint64_wrapping()] = manifest
	return ok(out)
}

// The command line `all` with the file resolved, or the usage error to print. A command
// takes a file when `root` declares its first argument as `file`.
// ms: allow_effect std.fs.read
export fn resolve_invocation(root &Command, all &List[String]) List[String]! {
	if all.is_empty() { return ok(all.clone()) }

	found := child_of(root, all[0])
	if found == null { return ok(all.clone()) }
	if all[0] == "check" { return resolve_check_target(found, all) }
	if not takes_file(found) { return ok(all.clone()) }

	command := all[0].clone()
	args := all.slice(1, all.length()).get().clone()
	resolved := if needs_default(args) {
		with_default_target(found, args)
	} else {
		args.clone()
	}

	if resolved.is_empty() {
		page := help_page_text(command)
		return error(Error(
			f"ms {command}: missing the file argument; pass a .ms file or a project ms.toml, e.g. ms {command} ms.toml\n\n{page}"
		))
	}

	file := resolved[0]
	if file.is_empty() {
		return error(Error(
			f"ms {command}: the file argument is empty; pass a .ms file, directory, or ms.toml"
		))
	}
	if file.starts_with("-") and file != "--" {
		return error(Error(
			f"unknown option {file} for ms {command}; run 'ms help {command}' for its options (put the file first, then options; with no file, ms uses ./ms.toml, which does not exist here, so pass a .ms file or a project ms.toml)"
		))
	}

	if not is_directory(file) {
		var plain = [command]
		plain.extend(resolved.clone())
		return ok(plain)
	}

	manifest := manifest_of(file)
	if not exists(manifest).get_or(false) {
		return error(Error(
			f"ms {command}: {file} is a directory without an ms.toml; pass a .ms file or a project ms.toml, e.g. ms {command} ms.toml"
		))
	}

	var out = [command]
	out.extend(resolved.clone())
	out[1] = manifest
	return ok(out)
}
