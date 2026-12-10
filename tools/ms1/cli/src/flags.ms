// What each command declares about its flags and arguments, read from the command tree
// so the parsers and the usage errors share one source.
import Command, FlagKind from "@std/cli/command.ms"

// The subcommand of `root` named `name`.
export fn child_of(root &Command, name &String) Command? {
	for child in root.children {
		if child.name == name { return child.clone() }
	}
	return null
}

// Whether `command` declares the flag spelled `arg` (`--name` or `-s`).
export fn known(command &Command, arg &String) Bool {
	for flag in command.flags {
		if arg == f"--{flag.name}" { return true }
		if not flag.short.is_empty() and arg == f"-{flag.short}" { return true }
	}

	return false
}

// Whether `arg` is a flag of `command` that consumes the next argument as its value.
export fn takes_value(command &Command, arg &String) Bool {
	for flag in command.flags {
		if flag.kind == FlagKind.Bool { continue }
		if arg == f"--{flag.name}" { return true }
		if not flag.short.is_empty() and arg == f"-{flag.short}" { return true }
	}

	return false
}

// Whether the command takes a file first: its first argument is named `file`.
export fn takes_file(command &Command) Bool {
	return not command.args.is_empty() and command.args[0].name == "file"
}
