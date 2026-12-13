import Arg, Command, Flag, FlagKind from "@std/cli/command.ms"

export fn cli_unknown_flag(name &String) Error {
	return Error(f"cli: unknown flag {name}", kind: "EINVAL")
}

export fn cli_unknown_command(name, path &String) Error {
	return Error(f"cli: unknown command {name} for {path}", kind: "EINVAL")
}

export fn cli_missing_value(name &String) Error {
	return Error(f"cli: flag {name} needs a value", kind: "EINVAL")
}

export fn cli_invalid_value(what, name, value, expected &String) Error {
	return Error(f"cli: {what} {name}: {value} is not {expected}", kind: "EINVAL")
}

export fn cli_missing_required(name &String) Error {
	return Error(f"cli: missing required {name}", kind: "EINVAL")
}

export fn cli_too_many_arguments(value &String) Error {
	return Error(f"cli: unexpected argument {value}", kind: "EINVAL")
}

export fn cli_invalid_schema(reason &String) Error {
	return Error(f"cli: invalid command schema: {reason}", kind: "EINVAL")
}

// Keeps the flags that descendants also accept.
export fn persistent_flags(flags &List[Flag]) List[Flag] {
	return flags.filter(flag => flag.persistent)
}

// Describes what a flag accepts, for errors.
export fn expected_text(kind FlagKind, choices &List[String]) String {
	if not choices.is_empty() { return "one of " + choices.join(", ") }

	return match kind {
		Bool => "true or false"
		Int => "an integer"
		Float => "a number"
		_ => "text"
	}
}

// Names the value a flag takes in help, such as `int` or `dev|prod`.
export fn value_hint(flag &Flag) String {
	if not flag.choices.is_empty() { return flag.choices.join("|") }

	return match flag.kind {
		Int => "int"
		Float => "float"
		_ => "text"
	}
}

// Returns whether `value` fits the flag's kind and choices.
export fn fits(kind FlagKind, choices &List[String], value &String) Bool {
	if not choices.is_empty() and not choices.contains(value) { return false }

	match kind {
		Bool => return value == "true" or value == "false"
		Int => return value.parse_int() != null
		Float => {
			number := value.parse_float()
			if number != null { return number.is_finite() }

			return false
		}
		_ => return true
	}
}

// Checks one flag name or short against names already seen.
fn claim(var seen &List[String], key, label &String) Void! {
	if seen.contains(key) { return error(cli_invalid_schema(f"duplicate {label}")) }

	seen.append(key.clone())
}

// Checks the flag names and shorts of a node, with those it inherits.
fn check_flag_names(all &List[Flag], where &String, var names &List[String]) Void! {
	var shorts List[String] = []

	for flag in all {
		if flag.name.is_empty() {
			return error(cli_invalid_schema(f"empty flag name in {where}"))
		}
		if flag.name == "help" {
			return error(cli_invalid_schema(f"flag help is reserved in {where}"))
		}

		claim(names, flag.name, f"flag {flag.name} in {where}")?
		if flag.short.is_empty() { continue }
		if flag.short.length() != 1 or flag.short == "h" or flag.short == "-" {
			return error(
				cli_invalid_schema(
					f"bad short {flag.short} for {flag.name} in {where}"
				)
			)
		}

		claim(shorts, flag.short, f"short -{flag.short} in {where}")?
	}
}

// Checks that each default fits its flag.
fn check_defaults(flags &List[Flag]) Void! {
	for flag in flags {
		text := flag.default
		if text != null and not fits(flag.kind, flag.choices, text) {
			return error(
				cli_invalid_schema(
					f"default {text} does not fit flag {flag.name}"
				)
			)
		}
	}
}

// Checks one positional argument; `last` says it is the final one.
fn check_arg(
	arg &Arg, last, optional_seen Bool, var names &List[String], where &String
) Void! {
	if arg.name.is_empty() or names.contains(arg.name) {
		return error(cli_invalid_schema(f"argument {arg.name} clashes in {where}"))
	}

	names.append(arg.name.clone())
	if arg.rest and not last {
		return error(
			cli_invalid_schema(
				f"rest argument {arg.name} must be last in {where}"
			)
		)
	}
	if arg.required and optional_seen {
		return error(cli_invalid_schema(
			f"required argument {arg.name} follows an optional one in {where}"
		))
	}
	if arg.kind == FlagKind.Bool or arg.kind == FlagKind.List {
		return error(cli_invalid_schema(
			f"argument {arg.name} in {where} must be String, Int or Float"
		))
	}
}

// Checks that subcommand names are usable and unique.
fn check_child_names(children &List[Command], where &String) Void! {
	var words List[String] = []

	for child in children {
		if child.name == "help" or child.name.is_empty() {
			return error(
				cli_invalid_schema(
					f"bad command name {child.name} in {where}"
				)
			)
		}

		claim(words, child.name, f"command {child.name} in {where}")?
	}
}

// Validates a node and everything below it; `inherited` holds ancestors' persistent
// flags.
export fn check_schema(node &Command, inherited &List[Flag], path &List[String]) Void! {
	where := path.join(" ")
	var names List[String] = []
	check_flag_names(inherited.concat(node.flags), where, names)?
	check_defaults(node.flags)?

	var optional_seen = false

	for index in 0..node.args.length() {
		arg := node.args[index]
		check_arg(arg, index == node.args.length() - 1, optional_seen, names, where)?
		if not arg.required { optional_seen = true }
	}

	check_child_names(node.children, where)?

	below := inherited.concat(persistent_flags(node.flags))
	for child in node.children {
		check_schema(child, below, path.concat([child.name.clone()]))?
	}
}
