// ms: allow_effect std.fs.write
// ms: allow_effect std.console.write
// ms: allow_effect std.process.run

// Resource ownership matrix (`make resource-matrix`): generates one program for each
// combination of a standard operation that takes, returns or discards a one-owner
// resource, a call form (direct call, or a method value called later) and an argument
// form (a temporary, or a named variable), then checks each one. A combination the
// checker rejects is fine: the rule is that anything `ms check` accepts must lower, run
// and close every resource it made exactly once. The oracle needs no expected output
// per case: `mk` prints
// `made-N`, `close` prints `closed-N`, and the two must match at exit, in Debug and Release.
// A new standard operation that stores, returns or discards a `T` belongs in OPERATIONS
// below. MS names the ms that runs the programs (default
// .artifacts/build/ci/src/cli/ms). Usage: ms run tools/resource-matrix.ms [--
// name-filter]
import (
	JsonValue, parse from "@std/data/json.ms",
	stdout from "@std/io/io.ms",
	arguments, working_directory from "@std/os/env.ms",
	temporary, write_file from "@std/os/fs.ms",
	run from "@std/os/process.ms",

	tool_ms from "./lib.ms",
)

HEADER := """
import Closeable, print from "@std/core.ms"

type Marker {
    id UInt
}

fn move Marker.close() Void! {
    print(f"closed-{self.id}")
}

fn saw(m Marker) Void {
    print(f"saw-{m.id}")
}

fn saw_opt(m Marker?) Void {
    print(f"saw-{m != null}")
}

fn mk(id UInt) Marker {
    print(f"made-{id}")
    return Marker(id)
}

fn run() Void {
"""
FOOTER := """
export fn main() Void {
    run()
}
"""

// One standard operation: the receiver it runs on, its method, its arguments (`@V@` is
// the resource argument) and what to do with a result.
type Operation {
	name, setup, receiver, method, arguments, binds, uses String
}

fn setup_of(key &String) String {
	if key == "list" { return "var items = [mk(1)]" }
	if key == "map" {
		return "var items = Map[Int, Marker]()\n    items.add(1, mk(1))"
	}
	if key == "optional_present" { return "held Marker? := mk(1)" }
	if key == "optional_absent" { return "held Marker? := null" }
	if key == "result_ok" { return "held Marker!Error := ok(mk(1))" }

	return "held Marker!Error := error(Error(\"x\"))"
}

// The operations, one row each: name | setup | receiver | method | arguments | binds |
// uses.
OPERATIONS := [
	"list_append | list | items | append | @V@ |  | ",
	"list_prepend | list | items | prepend | @V@ |  | ",
	"list_insert | list | items | insert | 0, @V@ |  | ",
	"list_set | list | items | set | 0, @V@ |  | ",
	"list_replace | list | items | replace | 0, @V@ | r := | saw(r)",
	"list_get_lent | list | items | get | 0 | r := | saw(r)",
	"list_pop | list | items | pop |  | r := | saw_opt(r)",
	"list_remove | list | items | remove | 0 |  | ",
	"list_get | list | items | get_or | 0, @V@ | r := | saw(r)",
	"result_map | result_ok | held | map | m => m.id | r := | print(f\"{r.is_ok()}\")",
	"map_add | map | items | add | 1, @V@ |  | ",
	"map_get | map | items | get | 1 | r := | print(f\"{r.is_some()}\")",
	"optional_or_else | optional_absent | held | or_else | () => @V@ | r := | saw_opt(r)",
	"result_and_then | result_ok | held | and_then | m => ok(m) | r := | print(f\"{r.is_ok()}\")",
	"result_err | result_error | held | err |  | r := | print(r.message)",
	"optional_get_present | optional_present | held | get_or | @V@ | r := | saw(r)",
	"optional_get_absent | optional_absent | held | get_or | @V@ | r := | saw(r)",
	"result_get_ok | result_ok | held | get_or | @V@ | r := | saw(r)",
	"result_get_error | result_error | held | get_or | @V@ | r := | saw(r)",
	"optional_get_lent | optional_present | held | get |  | r := | saw(r)",
	"result_get_lent | result_ok | held | get |  | r := | saw(r)",
	"result_to_optional | result_ok | held | to_optional |  | r := | saw_opt(r)",
	"result_error_ok | result_ok | held | error |  | r := | print(f\"{r.is_some()}\")",
	"result_error_failed | result_error | held | error |  | r := | print(f\"{r.is_some()}\")",
]

fn operations() List[Operation] {
	return OPERATIONS.map(
		row => Operation(
			name: field_of(row, 0),
			setup: setup_of(field_of(row, 1)),
			receiver: field_of(row, 2),
			method: field_of(row, 3),
			arguments: field_of(row, 4),
			binds: if field_of(row, 5) == "" {
				""
			} else {
				field_of(row, 5) + " "
			},
			uses: field_of(row, 6),
		)
	)
}

// The `index`th `|`-separated field of a table row, trimmed.
fn field_of(row &String, index Int) String {
	return row.split("|")[index].trim().clone()
}

// Standard operations that mention a type parameter and need no matrix row, each with
// the reason. An operation that returns, stores or discards a `T` does not belong here:
// add a row to `operations()`.
fn exempt() List[String] {
	return [
		"List.max: returns a copy of a Comparable and Clonable element, so a resource cannot reach it",
		"List.min: returns a copy of a Comparable and Clonable element, so a resource cannot reach it",
		"List.sum: declared T: Numeric, a set of number types, so a resource cannot reach it",
		"List.zip: declared T: Clonable and U: Clonable, so a resource cannot reach it",
		"nullable.clone: declared T: Clonable, so a resource cannot reach it",
		"nullable.to_optional: the prelude search lists Result.to_optional here, which has a row",
		"Map.map: the callback borrows each entry and builds new values",
		"Map.map_keys: declared U: Clonable, so a resource value cannot reach it",
		"Map.find: declared U: Clonable, so a resource value cannot reach it",
		"Map.keys: copies Hashable keys into a new list",
		"Set.add: gap: the matrix has no Hashable resource, so sets are not exercised yet",
		"Set.clear: gap: the matrix has no Hashable resource, so sets are not exercised yet",
		"Set.clone: gap: the matrix has no Hashable resource, so sets are not exercised yet",
		"Set.contains: gap: the matrix has no Hashable resource, so sets are not exercised yet",
		"Set.difference: gap: the matrix has no Hashable resource, so sets are not exercised yet",
		"Set.filter: gap: the matrix has no Hashable resource, so sets are not exercised yet",
		"Set.find: gap: the matrix has no Hashable resource, so sets are not exercised yet",
	]
}

// The type parameters of the standard type `name`, as the declarations write them.
fn type_parameters(name &String) List[String] {
	if name == "Map" { return ["T", "U"] }
	if name == "Result" { return ["T", "E"] }

	return ["T"]
}

// The words of a signature, split at the punctuation of types.
fn words(text &String) List[String] {
	var spaced = text.clone()
	for mark in ["(", ")", "[", "]", ",", ":", "?", "!", "=", "&", "<", ">", ";"] {
		spaced = spaced.replace(mark, " ")
	}
	return spaced.split(" ").filter(word => word != "").map(word => word.clone())
}

// The text of a signature outside its callbacks (inside the outermost parentheses, but
// not inside a nested pair), and its result (after the parameters).
type Signature {
	outside, result String
}

fn signature_parts(text &String) Signature {
	var depth = 0
	var parts = Signature(outside: "", result: "")

	for c in text.chars() {
		if c == "(" { depth += 1 }
		if depth == 0 and c != ")" { parts.result = f"{parts.result}{c}" }
		if depth == 1 and c != "(" { parts.outside = f"{parts.outside}{c}" }
		if c == ")" { depth -= 1 }
	}

	return parts
}

// Whether the declaration `signature` changes its receiver, or takes or returns one of
// `names` outside a callback.
fn mentions_parameter(signature &String, names &List[String]) Bool {
	if signature.contains("var fn") { return true }

	parts := signature.split("fn ")
	if parts.length() < 2 { return false }

	found := signature_parts(parts[1])
	return words(f"{found.outside} {found.result}").any(word => names.contains(word))
}

fn field(entry &JsonValue, key &String) String {
	value := entry.get(key)
	if value != null { return (value.as_string() or "").clone() }

	return ""
}

// Every `Type.operation` of the standard type whose declaration mentions a type
// parameter.
fn declared_operations(ms, name &String) List[String]! {
	ran := run(ms, ["search", f"prelude.{name}", "--json", "--limit", "300"]).wait()?
	page := parse(ran.stdout.decode_utf8() or "")?
	var found = List[String]()
	names := type_parameters(name.clone())
	all := page.get("matches")

	if all != null {
		for entry in (all.as_list() or []) {
			if field(entry, "kind") != "operation" { continue }
			if not mentions_parameter(field(entry, "type"), names.clone()) {
				continue
			}

			last := field(entry, "name").split(".")
			found.append(f"{name}.{last[last.length() - 1]}")
		}
	}

	return ok(found)
}

// How many standard operations that mention a type parameter have neither a row nor a
// reason.
fn uncovered(ms &String, ops &List[Operation]) Int {
	var known = List[String]()
	kinds := ["list", "map", "set", "optional", "result"]
	titles := ["List", "Map", "Set", "Nullable", "Result"]
	for o in ops {
		for i in 0..kinds.length() {
			if o.name.starts_with(f"{kinds[i]}_") {
				known.append(f"{titles[i]}.{o.method}")
			}
		}
	}
	for line in exempt() { known.append(line.split(":")[0].clone()) }

	var missing = 0

	for title in titles {
		listed := declared_operations(ms.clone(), title.clone())

		if listed.is_error() {
			missing += 1
			(
				stdout()
				.write(
					f"coverage: could not list {title}: {listed.err().message}\n"
				)
				.get()
			)
			continue
		}

		for name in listed.get() {
			if known.contains(name) { continue }

			missing += 1
			(
				stdout()
				.write(
					f"coverage: {name} mentions a type parameter but has no row in operations() and no reason in exempt()\n"
				)
				.get()
			)
		}
	}

	return missing
}

// The program for `o`, called as `call_form` (`direct` or `bound`), with its resource
// argument made as `arg_form`.
fn program(o &Operation, call_form, arg_form &String) String {
	var lines = [o.setup.clone()]
	var argument = ""

	if o.arguments.contains("@V@") {
		var value = "mk(2)"

		if arg_form == "named" {
			lines.append("v := mk(2)")
			value = "v"
		}

		argument = o.arguments.replace("@V@", value)
	} else {
		argument = o.arguments.clone()
	}

	if call_form == "bound" {
		lines.append(f"f := {o.receiver}.{o.method}")
		lines.append(f"{o.binds}f({argument})")
	} else {
		lines.append(f"{o.binds}{o.receiver}.{o.method}({argument})")
	}

	if o.uses != "" { lines.append(o.uses.clone()) }

	var body = ""
	for line in lines { body = f"{body}    {line}\n" }
	return f"{HEADER}\n{body}\}\n{FOOTER}\n"
}

// How many times `prefix` + `id` appears as a line, for each id made.
fn count(lines &List[String], prefix &String) Map[String, Int] {
	var counts = Map[String, Int]()

	for line in lines {
		if not line.starts_with(prefix) { continue }

		key := line.trim()
		counts.add(key.clone(), counts.get_or(key.clone(), 0) + 1)
	}

	return counts
}

// What the matrix has counted.
type Tally {
	checked, rejected, failures Int
}

// One generated program: the ms that checks it, its name and its file.
type Case {
	ms, name, file String
}

// The `call form` and `argument form` combinations every operation is generated in.
FORMS := [
	["direct", "temporary"], ["direct", "named"], ["bound", "temporary"],
	["bound", "named"]
]

// Whether the checker accepts the program; a rejection is counted, and reported when it
// is a parse error (this tool's bug) or when `filter` asks to see them.
fn accepted(var tally &Tally, case &Case, filter &String) Bool {
	verdict := run(case.ms.clone(), ["check", "--only", "types", case.file.clone()]).wait()
	if verdict.is_ok() and verdict.get().exit_code == 0 { return true }

	tally.rejected += 1

	why := if verdict.is_ok() { verdict.get().stderr.decode_utf8() or "" } else { "" }

	// Only a checker rule may reject a combination; a program that does not parse is
	// this tool's bug.
	if why.contains(": parse:") {
		tally.failures += 1
		print(f"generated: {case.name} does not parse: {why}")
	} else if filter != "" {
		print(f"rejected {case.name}: {why}")
	}

	return false
}

// The ids that the lines print after `prefix`.
fn ids_after(lines &List[String], prefix &String) List[String] {
	return lines.filter(line => line.starts_with(prefix)).map(
		line => line.slice(prefix.length(), line.length()).clone()
	)
}

// Whether the resources made are not each closed exactly once.
fn unbalanced(made, closed, lines &List[String]) Bool {
	if made.length() != closed.length() { return true }

	made_counts := count(lines, "made-")
	return made.any(
		id => (
			made_counts.get_or(f"made-{id}", 0) != (
				closed.filter(c => c == id).length().to_int() or 0
			)
		)
	)
}

// Runs the accepted program in one build type and checks every resource closes once.
fn run_build(var tally &Tally, case &Case, build &String) Void {
	tally.checked += 1

	ran := run(
		case.ms.clone(), ["run", case.file.clone(), "--build-type", build.clone()]
	).wait()

	if ran.is_error() {
		tally.failures += 1
		print(f"run: {case.name} ({build}) could not run {case.ms}")
		return
	}

	child := ran.get()

	if child.exit_code != 0 {
		tally.failures += 1

		why := child.stderr.decode_utf8() or ""
		print(f"exit: {case.name} ({build}) passed `ms check` but failed: {why}")
		return
	}

	lines := (child.stdout.decode_utf8() or "").split("\n").map(line => line.clone())
	made := ids_after(lines.clone(), "made-")
	closed := ids_after(lines.clone(), "closed-")

	if unbalanced(made.clone(), closed.clone(), lines) {
		tally.failures += 1
		print(
			f"ownership: {case.name} ({build}) made {made.join(",")} and closed {closed.join(",")}; each resource must close once ({case.file})"
		)
	}
}

// Generates `o` in every form, checks it, and runs what the checker accepts.
fn check_operation(
	var tally &Tally, ms, scratch &String, o &Operation, filter &String
) Void {
	for form in FORMS {
		name := f"{o.name}_{form[0]}_{form[1]}"
		if filter != "" and not name.contains(filter) { continue }

		file := f"{scratch}/{name}.ms"
		void write_file(file, program(o, form[0].clone(), form[1].clone())).wait().get()

		case := Case(ms: ms.clone(), name: name, file: file)
		if not accepted(tally, case, filter) { continue }

		for build in ["debug", "release"] { run_build(tally, case, build) }
	}
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root)
	scratch := temporary("ms-matrix-").get()
	var filter = ""
	for a in arguments() { filter = a.clone() }

	var tally = Tally(
		checked: 0, rejected: 0, failures: uncovered(ms.clone(), operations())
	)
	for o in operations() {
		check_operation(tally, ms.clone(), scratch.path(), o, filter)
	}
	print(
		f"matrix: {tally.checked} runs, {tally.rejected} combinations rejected by the checker, {tally.failures} failing"
	)

	if tally.checked == 0 {
		print("no combination ran")
		return 1
	}

	if tally.failures > 0 { return 1 }

	return 0
}
