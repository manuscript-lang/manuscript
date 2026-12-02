// The usage errors C `ms` words per command before it parses anything else
// (src/cli/): the package commands name their own mistakes, `init` and `dev` print
// their own usage. Known options come from each command's declared flags.
import (
	Command, FlagKind from "@std/cli/command.ms",

	help_page_text from "./help_command.ms",
)

// A usage error: the text to print, where it goes, and the exit status.
export type UsageProblem {
	text String
	status Int
	to_stdout Bool
}

// What a flag that takes a value asks for when it is last.
fn value_hint(flag String) String {
	if flag == "update" or flag == "as" { return "a package name such as @pg" }
	if flag == "version" { return "a requirement such as 1.2" }
	if flag == "tag" { return "a tag" }
	if flag == "sha" { return "a full commit" }

	return "a value"
}

fn child_of(root Command, name String) Command? {
	for child in root.children {
		if child.name == name { return child.clone() }
	}
	return null
}

fn known(command Command, arg String) Bool {
	for flag in command.flags {
		if arg == f"--{flag.name}" { return true }
		if not flag.short.is_empty() and arg == f"-{flag.short}" { return true }
	}

	return false
}

fn takes_value(command Command, arg String) Bool {
	for flag in command.flags {
		if arg == f"--{flag.name}" and flag.kind != FlagKind.Bool { return true }
	}
	return false
}

fn problem(text String, status Int) UsageProblem? {
	return UsageProblem(f"{text}\n", status, false)
}

// `ms install`, `ms add` and `ms remove`: "ms X: ..." wording.
fn package_problem(command Command, args List[String]) UsageProblem? {
	name := command.name.clone()
	var count = 0
	var at = 0

	while at < args.length() {
		arg := args[at]
		if arg == "--" { break }

		if arg.starts_with("-") {
			if not known(command, arg) {
				return problem(
					f"ms {name}: unknown option {arg}; run 'ms help {name}' for its options",
					2,
				)
			}

			if takes_value(command, arg) {
				if at + 1 >= args.length() {
					return problem(
						f"ms {name}: {arg} needs {value_hint(arg.cut_prefix("--") or arg.clone())}",
						1,
					)
				}

				at += 1
			}
		} else {
			count += 1
		}

		at += 1
	}

	if name == "add" and count == 0 {
		return problem(
			"ms add: name a repository URL: ms add <url> --version <requirement>",
			1,
		)
	}
	if name == "add" and count > 1 {
		return problem("ms add: one repository URL at a time", 1)
	}
	if name == "remove" and count != 1 {
		return problem("ms remove: name one package: ms remove @name", 1)
	}

	return null
}

fn init_problem(command Command, args List[String]) UsageProblem? {
	var directories = 0

	for arg in args {
		if arg == "--" { break }

		bad := if arg.starts_with("-") { not known(command, arg) } else { directories >= 1 }
		if bad {
			return problem(
				f"unexpected init argument: {arg}; ms init takes --lib or --workspace (not both) and at most one directory, e.g. ms init --lib greeter",
				2,
			)
		}

		if not arg.starts_with("-") { directories += 1 }
	}

	return null
}

fn dev_problem(args List[String]) UsageProblem? {
	if args.is_empty() { return UsageProblem(help_page_text("dev"), 0, true) }
	if args[0] == "doc" { return null }

	return UsageProblem(help_page_text("dev"), 2, false)
}

// The usage error for command line `all` (command first), or null when the command
// parses it itself.
export fn usage_problem(root Command, all List[String]) UsageProblem? {
	if all.is_empty() { return null }

	found := child_of(root, all[0])
	if found == null { return null }

	command := found.clone()
	args := all.slice(1, all.length()).get().clone()
	name := all[0]
	if name == "install" or name == "add" or name == "remove" {
		return package_problem(command, args)
	}
	if name == "init" { return init_problem(command, args) }
	if name == "dev" { return dev_problem(args) }
	if name == "lsp" and not args.is_empty() {
		return problem(
			"ms lsp: takes no arguments; it speaks LSP on standard input and output",
			2,
		)
	}

	return null
}
