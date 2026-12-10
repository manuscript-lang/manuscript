// ms: allow_effect std.env.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Embedded example check (`docs-check`): every `manuscript` fence in the book, the
// standard-library descriptions and the agent skill must still be valid Manuscript, so
// a syntax change that leaves a stale example fails the build. A fence carries a marker
// line above it, `<!-- manuscript-example: {"mode":"check"} -->`, naming how it is
// checked:
//   check     the fence is a whole module and must pass `ms check`
//   test      the fence is a whole module and its `test` blocks must pass `ms test`
//   bench     like run: the fence is a whole program with `bench` blocks
//   run       the fence is a whole program and must pass `ms check`; the book's example
//             tests run it and compare `stdout`
//   error     `ms check` must fail and print `contains`; a marker with `given` makes the
//             fence a snippet, checked like a fragment
//   fragment  a snippet. It is wrapped in a function with `given` as its parameters, after
//             `context`; with `given` it must type-check, without it only parse.
// A fence with no marker is a fragment that only parses, and under `documentation/` and
// `src/stdlib/` it is itself an error. Usage: ms run tools/example-check.ms [-- files]
import (
	parse from "@std/data/json.ms",
	arguments, working_directory from "@std/os/env.ms",
	read_file, temporary, write_file from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	seconds from "@std/time.ms",

	capture, env, tool_ms from "./lib.ms",
)

type Marker {
	mode String
	given List[String]?
	context, contains String?
}

type Example {
	file String
	line UInt
	mode String
	given List[String]
	snippet, typed Bool
	context, contains String
	marked Bool
	code String
}

// The directories whose files are scanned, with the extension of the files read there.
SCANNED := [
	["documentation/", ".md"], ["design/wiki/", ".md"],
	["extensions/agent-skill/", ".md"], ["skills/", ".md"], ["src/stdlib/", ".ms"]
]

// Where the examples live: the book, the standard-library descriptions, the agent
// skill, the wiki and the repository README. Design proposals are history and stay out.
fn scanned(path &String) Bool {
	if path == "README.md" { return true }
	return SCANNED.any(where => path.starts_with(where[0]) and path.ends_with(where[1]))
}

// Whether a fence without a marker is an error in this file.
fn needs_marker(path &String) Bool {
	return path.starts_with("documentation/") or path.starts_with("src/stdlib/")
}

fn is_open(line &String) Bool {
	for tag in ["```manuscript", "```ms"] {
		if line == tag or line.starts_with(tag + " ") or line.starts_with(tag + "{") {
			return true
		}
	}
	return false
}

// The marker JSON on a `<!-- manuscript-example: {...} -->` line, or empty.
fn marker_json(line &String) String {
	head := "<!-- manuscript-example: "
	if not line.starts_with(head) or not line.ends_with(" -->") { return "" }

	return line.slice(head.length(), line.length() - 4).clone()
}

// A `//` line comment's text, without the slashes and the one space after them; a line
// that is not a comment is returned unchanged.
fn uncomment(line &String) String {
	text := line.trim_start()
	if text == "//" { return "" }
	if text.starts_with("// ") {
		return text.slice(3, text.length()).clone()
	}

	return line.clone()
}

// Whether `line` is a `//` line comment.
fn is_comment(line &String) Bool {
	return line.trim_start().starts_with("//")
}

// The line as written: with the slashes of a commented fence removed.
fn raw_line(line &String, commented Bool) String {
	if commented { return uncomment(line) }
	return line.clone()
}

// Reads the marker JSON into `example`; false when it is not valid.
fn apply_marker(var example &Example, json &String) Bool {
	if m := parse[Marker](json) {
		example.mode = m.mode.clone()
		example.given = (m.given or []).clone()
		example.typed = m.given != null
		example.snippet = example.typed or m.mode == "fragment"
		example.context = (m.context or "").clone()
		example.contains = (m.contains or "").clone()
		return true
	}

	return false
}

// The example whose fence opens on line `at`, with what its marker above says.
fn example_at(
	path &String, lines &List[String], at UInt, commented Bool,
	var problems &List[String]
) Example {
	var example = Example(
		file: path.clone(), line: at + 1, mode: "fragment", given: [], snippet: false,
		typed: false, context: "", contains: "", marked: false, code: ""
	)
	if at == 0 { return example }

	json := marker_json(raw_line(lines[at - 1], commented).trim_end())
	if json == "" { return example }

	example.marked = true
	if not apply_marker(example, json) {
		problems.append(f"{path}:{at}: the marker is not valid JSON with a mode")
	}
	return example
}

// The index of the line that closes the fence opened above `from`, or the line count.
fn fence_end(lines &List[String], from UInt, commented Bool) UInt {
	var close = from
	while (
		close < lines.length() and raw_line(lines[close], commented).trim_end() != "```"
	) {
		close += 1
	}
	return close
}

// The examples of one file. A fence written in `//` comments is read with the slashes
// removed.
fn examples_of(path, text &String, var problems &List[String]) List[Example] {
	var found = List[Example]()
	lines := text.split("\n")
	var at UInt = 0

	while at < lines.length() {
		commented := path.ends_with(".ms") and is_comment(lines[at])

		if not is_open(raw_line(lines[at], commented).trim_end()) {
			at += 1
			continue
		}

		var example = example_at(path, lines.clone(), at, commented, problems)
		close := fence_end(lines.clone(), at + 1, commented)
		body := lines.drop(at + 1).take(close - at - 1).map(
			row => raw_line(row, commented)
		)
		example.code = body.join("\n") + "\n"
		if not example.marked and needs_marker(path) {
			problems.append(
				f"{path}:{at + 1}: add a `manuscript-example` marker above this fence, or use a `text` fence"
			)
		}
		found.append(example)
		at = close + 1
	}

	return found
}

// How many times `mark` occurs in `line`.
fn occurrences(line, mark &String) UInt {
	return line.split(mark).length() - 1
}

// Whether `line` starts a top-level declaration.
fn starts_declaration(line &String) Bool {
	for word in ["type ", "enum ", "interface ", "fn ", "export ", "test "] {
		if line.starts_with(word) { return true }
	}
	return false
}

// A fragment's lines sorted by where they go in the checked source.
type Fragment {
	imports, declarations, statements List[String]
}

// How many brackets `line` opens more than it closes.
fn balance(line &String) Int {
	opened := occurrences(line, "{") + occurrences(line, "(")
	closed := occurrences(line, "}") + occurrences(line, ")")
	return (opened.to_int() or 0) - (closed.to_int() or 0)
}

// The code's imports, its own declarations (when `wrap`), and the remaining statements.
fn split_fragment(code &String, wrap Bool) Fragment {
	var parts = Fragment(imports: [], declarations: [], statements: [])
	var open = 0

	for line in code.split("\n") {
		inside := open > 0

		if not inside and line.starts_with("import ") {
			parts.imports.append(line.clone())
		} else if wrap and (inside or starts_declaration(line)) {
			parts.declarations.append(line.clone())
			open = if open + balance(line) > 0 { open + balance(line) } else { 0 }
		} else {
			parts.statements.append(line.clone())
		}
	}

	return parts
}

// The source `ms` checks for a fragment: imports first, then `context`, then the
// snippet. Wrapped, the snippet's own declarations stay at the top level and its
// statements become the body of a function whose parameters are `given`.
fn fragment_source(e &Example, wrap Bool) String {
	parts := split_fragment(e.code, wrap)
	head := parts.imports.join("\n") + "\n" + e.context + "\n"
	if not wrap {
		return head + parts.statements.join("\n") + "\n"
	}

	silent := parts.statements.all(
		line => (line.trim() == "" or line.trim().starts_with("//"))
	)
	body := if silent { "return ok()" } else { parts.statements.join("\n") }
	return (
		head + parts.declarations.join("\n") + "\nfn example_fragment("
		+ e.given.join(", ") + ") Void! {\n" + body + "\n}\n"
	)
}

type Outcome {
	code Int
	text String
}

// The diagnostics of `text` that matter to a snippet: a name it only introduces to show
// a form is allowed to go unread.
fn real_errors(text &String) List[String] {
	var found = List[String]()

	for line in text.split("\n") {
		if not line.contains(".ms:") { continue }
		if line.contains("never read") { continue }

		found.append(line.clone())
	}

	return found
}

// Runs `ms <command> <file>` (`check` means `check --only types`) and returns the exit
// code and what it printed.
fn ms_run(ms, command, path &String) Outcome {
	args := if command == "check" {
		["check".clone(), "--only".clone(), "types".clone(), path.clone()]
	} else {
		[command.clone(), path.clone()]
	}
	opts := RunOptions(timeout: seconds(120), env: Map[String, String]())
	if out := run(ms.clone(), args, opts).wait() {
		return Outcome(
			code: out.exit_code,
			text: (out.stdout.decode_utf8() or "") + (out.stderr.decode_utf8() or "")
		)
	}

	return Outcome(code: 125, text: "ms did not run")
}

// Checks a snippet. One that names its `given` parameters is a function body, wrapped;
// one that does not is parsed as a module first, since it may hold only declarations,
// and wrapped when that fails to parse.
fn check_snippet(ms, scratch &String, e &Example, n Int) Outcome {
	if not e.typed {
		path := f"{scratch}/e{n}.ms"
		void write_file(path.clone(), fragment_source(e, false)).wait().get()

		whole := ms_run(ms, "check", path)
		if not whole.text.contains("parse:") { return whole }
	}

	wrapped_path := f"{scratch}/e{n}w.ms"
	void write_file(wrapped_path.clone(), fragment_source(e, true)).wait().get()

	wrapped := ms_run(ms, "check", wrapped_path)
	if wrapped.code != 0 and real_errors(wrapped.text).is_empty() {
		return Outcome(code: 0, text: wrapped.text)
	}

	return wrapped
}

// The reason a fragment is stale, or empty.
fn fragment_verdict(ms, scratch &String, e &Example, n Int) String {
	result := check_snippet(ms, scratch, e, n)
	if not e.typed and not result.text.contains("parse:") { return "" }
	if result.code == 0 { return "" }

	return first_line(result.text)
}

// The reason an example marked `error` is stale, or empty.
fn error_verdict(ms, scratch &String, e &Example, n Int) String {
	path := f"{scratch}/e{n}.ms"
	void write_file(path.clone(), e.code).wait().get()

	result := if e.snippet {
		check_snippet(ms, scratch, e, n)
	} else {
		ms_run(ms, "check", path)
	}
	if result.code == 0 {
		return "the example is marked `error` but passes `ms check`"
	}
	if not result.text.contains(e.contains) {
		return f"the diagnostic does not contain `{e.contains}`: {first_line(result.text)}"
	}

	return ""
}

// The reason an example is stale, or empty.
fn verdict(ms, scratch &String, e &Example, n Int) String {
	if e.mode == "fragment" { return fragment_verdict(ms, scratch, e, n) }
	if e.mode == "error" { return error_verdict(ms, scratch, e, n) }

	command := if e.mode == "test" { "test" } else { "check" }
	if not ["check", "run", "bench", "test"].contains(e.mode) {
		return f"unknown mode `{e.mode}`"
	}

	path := f"{scratch}/e{n}.ms"
	void write_file(path.clone(), e.code).wait().get()

	result := ms_run(ms, command, path)
	if result.code == 0 { return "" }

	return first_line(result.text)
}

fn first_line(text &String) String {
	for line in text.split("\n") {
		if line.trim() != "" { return line.clone() }
	}
	return "failed with no output"
}

// The files to scan: the arguments, else the tracked files that hold examples.
fn files_to_scan() List[String] {
	var files = arguments().map(f => f.clone())
	if not files.is_empty() { return files }

	listing := capture(env("GIT", "git"), ["ls-files"])
	return listing.split("\n").map(line => line.trim().clone()).filter(
		line => scanned(line)
	)
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root.clone())
	files := files_to_scan()

	if files.is_empty() {
		print("no files to scan; run from the repository root with git on PATH")
		return 1
	}

	scratch := temporary("ms-examples-").get()
	var problems = List[String]()
	var count = 0

	for f in files {
		bytes := read_file(f.clone()).wait()
		if bytes.is_error() { continue }

		text := (bytes.get().decode_utf8() or "").replace("\r\n", "\n")

		for e in examples_of(f, text, problems) {
			count += 1

			why := verdict(ms.clone(), scratch.path(), e.clone(), count)
			if why != "" {
				problems.append(f"{e.file}:{e.line}: [{e.mode}] {why}")
			}
		}
	}

	for p in problems { print(p) }
	print(f"checked {count} examples, {problems.length()} stale")
	if count == 0 or not problems.is_empty() { return 1 }

	return 0
}
