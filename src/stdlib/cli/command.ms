// ms: allow_effect std.console.write

import panic from "@std/core.ms"
/*
Command-line parsing for programs with nested subcommands, typed flags, positional arguments and generated help.

A `Command` holds a schema (`flags`, `args`), `children`, and a handler. `command[T]` builds a leaf whose handler
receives your own options record `T`: every flag and argument is stored under its name (dashes become underscores),
and the record is decoded from those values like `json.parse[T]`, so each field needs a flag or argument with its name
and a matching type. Flags and arguments without a field, such as inherited persistent flags, are ignored.
Parsing reads only the `List[String]` you give it; pass `arguments()` from `@std/os/env.ms` in `main`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms"
import arguments from "@std/os/env.ms"

type Greeting {
    name String
    shout Bool
}

fn greet(options Greeting) Int! {
    return ok(0)
}

fn main() Int {
    greeting := command[Greeting](
        name: "greet",
        about: "Print a greeting",
        flags: [Flag("shout", FlagKind.Bool, "s", help: "Uppercase the greeting")],
        args: [Arg("name", help: "Who to greet")],
        run: options => greet(options)
    )
    return Command(name: "tool", children: [greeting]).execute(arguments())
}
```
*/
import (
	Align, Table from "@std/cli/table.ms",
	Data from "@std/core.ms",
	parse, stringify from "@std/data/json.ms",
	stderr, stdout from "@std/io/io.ms",

	cli_invalid_schema,
	cli_invalid_value,
	cli_missing_required,
	cli_missing_value,
	cli_too_many_arguments,
	cli_unknown_command,
	cli_unknown_flag from "@std/internal/process/command_errors.ms",
	check_schema,
	expected_text,
	fits,
	is_bool,
	is_list,
	persistent_flags,
	value_hint from "@std/internal/process/command_schema.ms",
)

// What a flag accepts. Each case fills the record field of the same language type.
export enum FlagKind {
	// `Bool` field. Present or absent; `--name`, `--name=false` and `--no-name` are accepted.
	Bool
	// `String` field. Any text. The value may begin with a dash (`--name=-x` or `--name -x`).
	String
	// `Int` field. A whole number that fits in Int; other text returns an Error with kind `"EINVAL"`.
	Int
	// `Float` field. A finite decimal number that parses as Float; other text, including NaN
	// and infinities, returns an Error with kind `"EINVAL"`.
	Float
	// `List[String]` field. The flag may repeat; every occurrence is kept in order.
	List
}

// A named option such as `--port 8080` or `-p 8080`.
export type Flag {
	// The long name without dashes; also the key `Matches` reads it by.
	name String
	// What the flag accepts, and so the type of the record field; defaults to String.
	kind FlagKind = FlagKind.String
	// One-letter alias used as `-p`; empty for none. A value follows as `-p 8080` or
	// `-p=8080`; short flags do not combine (`-vd`) or attach a value (`-p8080`).
	short String = ""
	// Text used when the flag is absent; null for no default. A Bool defaults to false.
	default String?
	// One line shown in help.
	help String = ""
	// Absence is an error when there is no default. A Bool or List flag is never absent
	// (false or empty), so `required` has no effect on it.
	required Bool = false
	// Also accepted by every subcommand below the command that declares it.
	persistent Bool = false
	// When not empty, every value must be one of these texts; use with String and List
	// flags.
	choices List[String] = []
}

// A positional argument, bound in declaration order.
export type Arg {
	// The key `Matches` reads it by.
	name String
	// One line shown in help.
	help String = ""
	// Absence is an error. A required argument may not follow an optional one.
	required Bool = true
	// Takes every remaining word as a list; only the last argument may be rest.
	rest Bool = false
	// What the argument accepts: `String` (the default), `Int` or `Float`. An `Int` or
	// `Float` argument fills a record field of that type and fails the run when the word
	// does not parse. `Bool` and `List` are not positional kinds, and a `rest` argument
	// is always `List[String]`.
	kind FlagKind = FlagKind.String
}

/*
The values one invocation produced.

Reading a name the schema does not declare, or reading it as the wrong kind, is a programmer error and faults.
A flag with a default or `required`, and a required argument, always has a value.
*/
export type Matches {
	// Text values by flag or argument name; a List flag or rest argument holds several.
	values Map[String, List[String]] = Map[String, List[String]]()
	// The command names walked from the root, root included.
	path List[String] = []
	// The JSON literal for each supplied value by field name (dashes in names become
	// underscores); decoded by `command`.
	fields Map[String, String] = Map[String, String]()
}

// Returns the text of a flag or argument.
fn Matches.string(name &String) String {
	return (self.values.get(name) or panic("called get() on null"))[0].clone()
}

// Returns an Int flag or argument value.
fn Matches.int(name &String) Int {
	return self.string(name).parse_int() or panic("called get() on null")
}

// Returns a Float flag or argument value.
fn Matches.float(name &String) Float {
	return self.string(name).parse_float() or panic("called get() on null")
}

// Returns a Bool flag value; absent is false.
fn Matches.bool(name &String) Bool {
	return self.string(name) == "true"
}

// Returns every value of a List flag or rest argument, in order; empty when absent.
fn Matches.list(name &String) List[String] {
	return self.values.get_or(name, []).clone()
}

// Returns the text, or null for an optional argument or flag that was not supplied.
fn Matches.string_or_null(name &String) String? {
	items := self.values.get(name)
	if items != null {
		if not items.is_empty() { return items[0].clone() }
	}
	return null
}

// Returns an Int value, or null when absent.
fn Matches.int_or_null(name &String) Int? {
	text := self.string_or_null(name)
	if text != null { return text.parse_int() }

	return null
}

// Returns a Float value, or null when absent.
fn Matches.float_or_null(name &String) Float? {
	text := self.string_or_null(name)
	if text != null { return text.parse_float() }

	return null
}

// Wording of usage errors, for a program with its own house style. A text may use
// `{flag}`, the offending option, and `{command}`, the words that selected the command
// without the program name. An empty text keeps the default message.
export type UsageStyle {
	// An option that no command in the chain declares.
	unknown_flag String = ""
	// A flag that needs a value but was last on the line.
	missing_value String = ""
	// Printed after a usage error in place of "Run '<program> --help' for usage.".
	hint String = ""
	// True prints nothing after a usage error, whatever `hint` says.
	no_hint Bool = false
}

/*
A command or command group: its schema, subcommands and handler.

A group is a Command with `children`. Build a leaf with `command[T]`, then call `execute(arguments())` from `main`. Start with the [complete CLI recipe](../../../cookbook/command-line.md#parse-subcommands-and-flags); use `exec` directly when you need `Matches`.
*/
export type Command {
	// The word that selects this node; the program name for the root.
	name String
	// One line shown in help.
	about String = ""
	// Flags declared here; persistent ones also apply below.
	flags List[Flag] = []
	// Positional arguments in order.
	args List[Arg] = []
	// Subcommands in help order; their names must be unique, nonempty and not `help`.
	children List[Command] = []
	// Runs after a successful parse; the returned Int is the exit status.
	exec fn(&Matches) Int! = m => ok(0)
	// How usage errors read. Set it on the root; the default keeps the `cli:` wording.
	usage UsageStyle = UsageStyle()
}

// Checks the command tree, resolves the subcommand chain, and validates flags and
// arguments. Returns `Help` for `-h`, `--help`, a leading `help` word, or a group
// invoked without a subcommand; an invalid schema or usage error returns `EINVAL`.
fn Command.parse(argv &List[String]) Parsed! {
	check_schema(self, [], [self.name.clone()])?
	return walk(self, argv)
}

// Parses `argv`, writes help to stdout or the error plus a usage hint to stderr,
// and runs the handler. Returns the handler's status, 0 after help, 1 when the
// handler fails and 2 for a usage error.
fn Command.execute(argv &List[String]) Int {
	parsed := self.parse(argv)

	if parsed.is_error() {
		hint := if self.usage.no_hint {
			""
		} else if self.usage.hint.is_empty() {
			f"\nRun '{self.name} --help' for usage."
		} else {
			f"\n{self.usage.hint}"
		}
		void stderr().write(f"{parsed.err().message}{hint}\n").get()
		return 2
	}

	match parsed.get().clone() {
		Help(text) => {
			void stdout().write(text).get()
			return 0
		}
		Run(matches) => {
			result := self.run(matches)

			if result.is_error() {
				void stderr().write(result.err().message + "\n").get()
				return 1
			}

			return result.get()
		}
	}
}

// Runs the handler of the command `matches.path` names, as `parse` resolved it, and
// returns its exit status. The path starts at this node's name; an unknown path is
// an `EINVAL` error.
fn Command.run(matches &Matches) Int! {
	if not matches.path.is_empty() and matches.path[0] == self.name {
		node := node_at(self, matches.path, 1)
		if node != null {
			return node.exec(matches)
		}
	}

	return error(cli_unknown_command(matches.path.join(" "), self.name.clone()))
}

// Returns the help text for the command reached by following `path` from this node,
// or null for an unknown path.
fn Command.help(path &List[String] = []) String? {
	rendered := help_at(self, path, 0, [self.name.clone()], [])
	if rendered.is_error() { return null }

	return rendered.get()
}

// Returns the child named `word`, or null; the result reads the child in place.
fn hold Command.child(word &String) &Command? {
	for candidate in self.children {
		if candidate.name == word { return candidate }
	}
	return null
}

// The outcome of parsing: help text to show, or a node ready to run.
export enum Parsed {
	// `-h`, `--help`, a leading `help` word, or a group invoked without a subcommand.
	Help(
		// The rendered help ending in a newline, ready to write to stdout.
		text String
	)
	// A leaf to run: `Command.run` passes the values to the handler at `matches.path`.
	Run(
		// The values to pass the handler; `path` names the command reached from the
		// root.
		matches Matches
	)
}

// The command reached by following `path` from `from` on, or null for an unknown word.
fn node_at(hold node &Command, path &List[String], from UInt) &Command? {
	if from >= path.length() { return node }

	next := node.child(path[from])
	if next != null { return node_at(next, path, from + 1) }

	return null
}

// The help of the command reached by following `words` from `from` on, under `names`
// and the persistent flags `inherited` so far; an unknown word is an error naming the
// path reached.
fn help_at(
	node &Command, words &List[String], from UInt, names &List[String],
	inherited &List[Flag]
) String! {
	if from >= words.length() { return ok(render_help(node, names, inherited)) }

	next := node.child(words[from])
	if next != null {
		return help_at(
			next, words, from + 1, names.concat([words[from].clone()]),
			inherited.concat(persistent_flags(node.flags))
		)
	}

	return error(cli_unknown_command(words[from].clone(), names.join(" ")))
}

/*
Builds a leaf command whose handler receives the options record `T`.

Each field of `T` is filled from the flag or argument with its name, dashes written as underscores, and has the
type its kind names:

| declared | field type |
| --- | --- |
| `FlagKind.Bool` | `Bool` (absent is false) |
| `FlagKind.String` | `String` |
| `FlagKind.Int` | `Int` |
| `FlagKind.Float` | `Float` |
| `FlagKind.List`, and a `rest` argument | `List[String]` (absent is empty) |
| `Arg` with `kind` `Int` or `Float` | `Int` or `Float` |
| any other `Arg` | `String` |

A flag with neither a default nor `required`, and an optional `Arg`, needs an `...?` field, which is `null`
when absent. A field with no matching value, or of the wrong type, fails the run with an `Error` with kind `"EINVAL"`. The
handler returns the exit status.
*/
export fn command[T Data](
	name String,
	move run fn(&T) Int!,
	about String = "",
	flags List[Flag] = [],
	args List[Arg] = []
) Command {
	return Command(
		name: name, about: about, flags: flags, args: args,
		exec: matches => run(decode[T](matches)?)
	)
}

// Builds `T` from the JSON literals of the supplied values.
fn decode[T Data](matches &Matches) T! {
	var members = matches.fields.entries().map(
		entry => (stringify(entry.key.clone()).get() + ":" + entry.value)
	)
	parsed := parse[T]("{" + members.join(",") + "}")
	return parsed.map_error(
		cause => cli_invalid_schema(
			f"options record does not match the declared flags and arguments: {cause.message}"
		)
	)
}

// Renders one supplied value as the JSON literal for its kind.
fn literal(kind FlagKind, text &String) String {
	match kind {
		Bool => return text.clone()
		Int => return f"{(text.parse_int() or 0)}"
		Float => return f"{(text.parse_float() or 0.0)}"
		_ => return stringify(text.clone()).get_or("\"\"")
	}
}

// Collects the JSON literal of every supplied flag and argument for `command`.
fn collect_fields(
	values &Map[String, List[String]], flags &List[Flag], args &List[Arg]
) Map[String, String] {
	var fields = Map[String, String]()

	for flag in flags {
		items := values.get_or(flag.name, [])

		if is_list(flag.kind) {
			fields[field_name(flag.name)] = stringify(items.clone()).get()
		} else if not items.is_empty() {
			fields[field_name(flag.name)] = literal(flag.kind, items[0].clone())
		}
	}

	for arg in args {
		items := values.get_or(arg.name, [])

		if arg.rest {
			fields[field_name(arg.name)] = stringify(items.clone()).get()
		} else if not items.is_empty() {
			fields[field_name(arg.name)] = literal(arg.kind, items[0].clone())
		}
	}

	return fields
}

// Maps a flag or argument name to its record field name.
fn field_name(name &String) String {
	return name.replace("-", "_")
}

// Finds a flag by long name or one-letter alias.
fn find_flag(flags &List[Flag], key &String, long Bool) Flag? {
	for flag in flags {
		if long and flag.name == key { return flag.clone() }
		if not long and not flag.short.is_empty() and flag.short == key {
			return flag.clone()
		}
	}

	return null
}

// Stores one flag occurrence after checking it against the kind.
fn store(var values &Map[String, List[String]], flag &Flag, value &String) Void! {
	if not fits(flag.kind, flag.choices, value) {
		return error(cli_invalid_value(
			"flag", flag.name.clone(), value, expected_text(flag.kind, flag.choices)
		))
	}

	if is_list(flag.kind) {
		var items = values.get_or(flag.name, []).clone()
		items.append(value.clone())
		values[flag.name.clone()] = items
		return ok()
	}

	values[flag.name.clone()] = [value.clone()]
}

// The index of the child of `node` called `word`, or null.
fn child_index(node &Command, word &String) UInt? {
	for index in 0..node.children.length() {
		if node.children[index].name == word { return index }
	}
	return null
}

// What one token did to the parse.
enum Step {
	// Read it; go on to the next token.
	Continue
	// Parsing ends with this outcome.
	Stop(outcome Parsed)
	// The token names the child at this index; continue there.
	Enter(child UInt)
}

// A flag found by name and whether it was written `--no-name`.
type FlagUse {
	flag Flag
	negated Bool
}

// Finds the flag a token names, or the Bool flag `--no-name` negates.
fn resolve_flag(flags &List[Flag], key &String, long Bool) FlagUse? {
	flag := find_flag(flags, key, long)
	if flag != null { return FlagUse(flag: flag, negated: false) }
	if not long or not key.starts_with("no-") { return null }

	positive := find_flag(flags, key.view(3, key.length()), true)
	if positive != null and is_bool(positive.kind) {
		return FlagUse(flag: positive, negated: true)
	}

	return null
}

// Resolves subcommands, flags and positionals from `argv`.
fn walk(root &Command, argv &List[String]) Parsed! {
	return walk_from(
		root,
		Walk(
			argv: argv.clone(), path: [root.name.clone()], inherited: [],
			style: root.usage.clone(), values: Map[String, List[String]](), words: [],
			index: 0, literal: false
		),
	)
}

// The state of one parse: the words and flag values collected so far and how far into
// `argv` it has read, below the node reached by `path` with the persistent flags
// `inherited` of its ancestors.
type Walk {
	argv List[String]
	path List[String]
	inherited List[Flag]
	style UsageStyle
	values Map[String, List[String]]
	words List[String]
	index UInt
	literal Bool
}

// Applies a Bool flag: `--no-name` clears it, `--name=value` sets it, `--name` sets it
// true. `at` is where the `=` is in `body`, if there is one.
fn var Walk.apply_bool(flag &Flag, negated Bool, body &String, at UInt?) Void! {
	if negated {
		self.values[flag.name.clone()] = ["false"]
		return ok()
	}

	var supplied = "true"
	cut := at
	if cut != null { supplied = body.view(cut + 1, body.length()).clone() }
	return store(self.values, flag, supplied)
}

// Applies the flag a `-x`, `--name`, `--name=value` or `--name value` token names.
fn var Walk.apply_flag(node &Command, token &String) Void! {
	flags := self.inherited.concat(node.flags)
	long := token.starts_with("--")
	body := token.view(if long { 2 } else { 1 }, token.length())
	cut := body.index_of("=")
	key := body.view(0, cut or body.length())
	use := ok_or(
		resolve_flag(flags, key, long), unknown_flag_error(self.style, token, self.path)
	)?
	if is_bool(use.flag.kind) {
		return self.apply_bool(use.flag, use.negated, body, cut)
	}

	at := cut
	if at != null {
		return store(self.values, use.flag, body.view(at + 1, body.length()).clone())
	}
	if self.index >= self.argv.length() {
		return error(missing_value_error(self.style, token, self.path))
	}

	store(self.values, use.flag, self.argv[self.index].clone())?
	self.index += 1
}

// Reads a token that is not a flag: a subcommand word, `help <path>`, or a positional.
fn var Walk.positional(node &Command, token &String) Step! {
	if self.words.is_empty() {
		next := child_index(node, token)
		if next != null { return ok(Step.Enter(next)) }

		if token == "help" and not node.children.is_empty() {
			text := help_at(node, self.argv, self.index, self.path, self.inherited)?
			return ok(Step.Stop(Parsed.Help(text)))
		}
	}

	self.words.append(token.clone())
	return ok(Step.Continue)
}

// Reads one token.
fn var Walk.consume(node &Command, token &String) Step! {
	if self.literal {
		self.words.append(token.clone())
		return ok(Step.Continue)
	}

	if token == "--" {
		self.literal = true
		return ok(Step.Continue)
	}

	if token == "-h" or token == "--help" {
		return ok(Step.Stop(Parsed.Help(render_help(node, self.path, self.inherited))))
	}

	if token.starts_with("-") and token.length() > 1 {
		self.apply_flag(node, token)?
		return ok(Step.Continue)
	}

	return self.positional(node, token)
}

// Ends the parse at `node`: help for a group invoked bare, else the bound values.
fn move Walk.finish(node &Command) Parsed! {
	if not node.children.is_empty() and self.words.is_empty() {
		return ok(Parsed.Help(render_help(node, self.path, self.inherited)))
	}

	var values = self.values
	bind(node, self.words, values, self.path)?

	flags := self.inherited.concat(node.flags)
	for flag in flags {
		fill(values, flag)?
	}

	fields := collect_fields(values, flags, node.args)
	return ok(Parsed.Run(Matches(values, self.path.clone(), fields)))
}

// Resolves `argv` from the walk's position on at `node`. A subcommand word continues at
// the child.
fn walk_from(node &Command, state Walk) Parsed! {
	var w = state

	while w.index < w.argv.length() {
		token := w.argv[w.index].clone()
		w.index += 1

		match w.consume(node, token)? {
			Step.Continue => continue
			Step.Stop(done) => return ok(done)
			Step.Enter(at) => {
				w.path = w.path.concat([node.children[at].name.clone()])
				w.inherited = w.inherited.concat(persistent_flags(node.flags))
				return walk_from(node.children[at], w)
			}
		}
	}

	return w.finish(node)
}

// Assigns one positional word to an argument, or the rest of them to a rest argument.
fn bind_arg(
	arg &Arg, words &List[String], var values &Map[String, List[String]], var next &UInt
) Void! {
	if arg.rest {
		remaining := words.drop(next)
		if arg.required and remaining.is_empty() {
			return error(cli_missing_required(arg.name.clone()))
		}

		values[arg.name.clone()] = remaining
		next = words.length()
		return ok()
	}

	if next >= words.length() {
		if arg.required { return error(cli_missing_required(arg.name.clone())) }
		return ok()
	}

	if not fits(arg.kind, [], words[next]) {
		return error(cli_invalid_value(
			"argument", arg.name.clone(), words[next].clone(),
			expected_text(arg.kind, [])
		))
	}

	values[arg.name.clone()] = [words[next].clone()]
	next += 1
}

// Assigns positional words to the node's arguments.
fn bind(
	node &Command, words &List[String], var values &Map[String, List[String]],
	path &List[String]
) Void! {
	var next UInt = 0
	for arg in node.args {
		bind_arg(arg, words, values, next)?
	}

	if next < words.length() {
		if node.args.is_empty() and not node.children.is_empty() {
			return error(cli_unknown_command(words[next].clone(), path.join(" ")))
		}
		return error(cli_too_many_arguments(words[next].clone()))
	}
}

// Applies the default of an absent flag or reports a missing required one.
fn fill(var values &Map[String, List[String]], flag &Flag) Void! {
	if values.contains(flag.name) { return ok() }

	text := flag.default

	if text != null {
		values[flag.name.clone()] = [text.clone()]
		return ok()
	}

	if is_bool(flag.kind) {
		values[flag.name.clone()] = ["false"]
		return ok()
	}

	if is_list(flag.kind) {
		values[flag.name.clone()] = []
		return ok()
	}

	if flag.required { return error(cli_missing_required(f"--{flag.name}")) }
}

// The `Usage:` line body for one node.
fn usage_line(node &Command, path &List[String], inherited &List[Flag]) String {
	var usage = "  " + path.join(" ")
	if not node.children.is_empty() { usage += " <command>" }
	if not node.flags.is_empty() or not inherited.is_empty() { usage += " [flags]" }

	for arg in node.args {
		label := arg.name + (if arg.rest { "..." } else { "" })
		usage += if arg.required { f" <{label}>" } else { f" [{label}]" }
	}

	return usage
}

// A titled two-column table of `rows`, empty for no rows.
fn table_section(title &String, rows &List[List[String]]) String {
	if rows.is_empty() { return "" }

	var table = Table(columns: [Align.Left, Align.Left], indent: 2)
	for row in rows {
		help_row(table, row)
	}
	return f"\n{title}:\n{table.render()}\n"
}

// Renders usage, commands, arguments and flags for one node.
fn render_help(node &Command, path &List[String], inherited &List[Flag]) String {
	var out = ""
	if not node.about.is_empty() { out += f"{node.about}\n\n" }
	out += f"Usage:\n{usage_line(node, path, inherited)}\n"
	out += table_section(
		"Commands",
		node.children.map(child => [child.name.clone(), child.about.clone()])
	)
	out += table_section(
		"Arguments", node.args.map(arg => [arg.name.clone(), arg.help.clone()])
	)
	out += flag_section("Flags", node.flags.concat([help_flag()]))
	out += flag_section("Global Flags", inherited)
	return out
}

// The built-in help flag, shown but handled by the parser.
fn help_flag() Flag {
	return Flag(name: "help", kind: FlagKind.Bool, short: "h", help: "Show help")
}

// Renders a titled flag list, aligned; empty for no flags.
fn flag_section(title &String, flags &List[Flag]) String {
	if flags.is_empty() { return "" }

	var table = Table(columns: [Align.Left, Align.Left], indent: 2)

	for flag in flags {
		var label = if not flag.short.is_empty() { f"-{flag.short}, " } else { "    " }
		label += f"--{flag.name}"
		if not is_bool(flag.kind) { label += f" <{value_hint(flag)}>" }

		var help = flag.help.clone()
		text := flag.default
		if text != null { help += f" (default {text})" }
		if flag.required { help += " (required)" }
		help_row(table, [label, help])
	}

	return f"\n{title}:\n{table.render()}\n"
}

// Adds a help row. Help text is single-line: tabs and line breaks become spaces; a row
// with other controls is omitted.
fn help_row(var table &Table, row &List[String]) Void {
	var cells = row.map(cell => cell.replace_each({"\n": " ", "\t": " ", "\r": " "}))
	if table.add(cells).is_error() { return }
}

fn styled(text, flag &String, path &List[String]) String {
	return text.replace("{flag}", flag).replace("{command}", path.drop(1).join(" "))
}

fn unknown_flag_error(style &UsageStyle, name &String, path &List[String]) Error {
	if style.unknown_flag.is_empty() { return cli_unknown_flag(name) }
	return Error(styled(style.unknown_flag, name, path), kind: "EINVAL")
}

fn missing_value_error(style &UsageStyle, name &String, path &List[String]) Error {
	if style.missing_value.is_empty() { return cli_missing_value(name) }
	return Error(styled(style.missing_value, name, path), kind: "EINVAL")
}
