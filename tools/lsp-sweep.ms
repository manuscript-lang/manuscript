// ms: allow_effect std.fs.read
// ms: allow_effect std.process.read

// Language-server sweep (`ctest -R lsp_sweep`): opens standard-library modules through
// `ms lsp`, asks for the definition and hover of every identifier in code, and fails when
//   - a definition lands on text that is not the identifier asked about (a jump to the wrong place), or
//   - more identifiers than the ceiling below have no hover (navigation stopped working in some construct).
// Every standard-library module is swept unless arguments name the modules (paths below
// src/stdlib). MS names the ms to run (default .artifacts/build/ci/src/cli/ms).
// Usage: ms run tools/lsp-sweep.ms [-- bytes.ms os/path.ms]
import (
	Bytes from "@std/bytes.ms",
	JsonValue from "@std/data/json.ms",
	GlobOptions, glob, read_file from "@std/os/fs.ms",
	RunOptions, args, run, working_directory from "@std/os/process.ms",
	seconds from "@std/time.ms",

	json_frames, lsp_frame, tool_ms from "./lib.ms",
)

// Identifiers with no hover that the sweep tolerates: none. Raise it never.
fn ceiling() Int {
	return 0
}

// How many identifiers without hover the sweep names.
fn shown_limit() Int {
	return 1000
}

// Words that are not names: keywords, literals and the primitive types.
fn skipped() List[String] {
	return [
		"fn", "var", "let", "type", "enum", "interface", "opaque", "extern", "export",
		"import", "from", "return", "if", "else", "for", "in", "while", "match",
		"break", "continue", "defer", "move", "hold", "and", "or", "not", "true",
		"false", "null", "void", "test", "bench", "const", "as", "is", "self", "Self",
		"Int", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64",
		"UInt", "Float", "Float32", "Float64", "Bool", "String", "Void", "Never",
		"Bytes", "Error", "ok", "error", "some", "default", "ms", "_", "std", "throws",
		"spawn", "try", "catch", "yield", "await", "async", "unsafe", "pub", "static",
		"impl", "where", "ref"
	]
}

// One word asked about: where it is, and what the server answered.
type Probe {
	module String
	line, column UInt
	word String
}

fn is_word_byte(b UInt8) Bool {
	return (
		(b >= b'a' and b <= b'z') or (b >= b'A' and b <= b'Z')
		or (b >= b'0' and b <= b'9') or b == b'_'
	)
}

// Where scanning continues after the token at a position, and what it was.
type Token {
	end UInt
	word, in_block Bool
}

// Whether the two bytes at `at` are `first` then `second`.
fn pair(bytes &Bytes, at UInt, first, second UInt8) Bool {
	return (
		at + 1 < bytes.length() and bytes.get(at) == first
		and bytes.get(at + 1) == second
	)
}

// The index after the quoted literal (`"` or `'`) that opens at `at`.
fn quoted_end(bytes &Bytes, at UInt, quote UInt8) UInt {
	var end = at + 1

	while end < bytes.length() and bytes.get(end) != quote {
		if bytes.get(end) == b'\\' { end += 2 } else { end += 1 }
	}

	return end + 1
}

fn word_end(bytes &Bytes, at UInt) UInt {
	var end = at
	while end < bytes.length() and is_word_byte(bytes.get(end)) { end += 1 }
	return end
}

// The token at `at`: a word (a name unless it starts with a digit), a comment, a text
// or byte literal, or one other byte. `in_block` says whether a block comment is open
// after it.
fn next_token(bytes &Bytes, at UInt, in_block Bool) Token {
	if in_block {
		closes := pair(bytes, at, 42, 47)
		var width UInt = 1
		if closes { width = 2 }
		return Token(end: at + width, word: false, in_block: not closes)
	}

	if pair(bytes, at, 47, 47) {
		return Token(end: bytes.length(), word: false, in_block: false)
	}
	if pair(bytes, at, 47, 42) {
		return Token(end: at + 2, word: false, in_block: true)
	}
	if pair(bytes, at, b'b', b'\'') {
		return Token(
			end: quoted_end(bytes, at + 1, b'\''), word: false, in_block: false
		)
	}

	b := bytes.get(at)
	if b == b'"' {
		return Token(end: quoted_end(bytes, at, b'"'), word: false, in_block: false)
	}
	if not is_word_byte(b) { return Token(end: at + 1, word: false, in_block: false) }

	return Token(end: word_end(bytes, at), word: b < b'0' or b > b'9', in_block: false)
}

// Whether `word`, ending at `end`, is a name: not a keyword, and not the `f` or `r` of
// a prefixed text literal.
fn is_name(word &String, bytes &Bytes, end UInt) Bool {
	prefix := (
		(word == "f" or word == "r") and end < bytes.length() and bytes.get(end) == b'"'
	)
	return not prefix and not skipped().contains(word)
}

// What the scan carries from line to line: an open block comment or `"""` literal.
type Scan {
	in_block, in_text Bool
}

// The identifiers written in code on one line.
fn line_probes(module, line &String, number UInt, var scan &Scan) List[Probe] {
	var found = List[Probe]()
	bytes := line.to_bytes()
	if (0..bytes.length()).any(i => bytes.get(i) >= 128) { return found }

	var at UInt = 0

	while at < bytes.length() {
		token := next_token(bytes, at, scan.in_block)
		scan.in_block = token.in_block

		word := line.slice(at, token.end)
		if token.word and is_name(word, bytes, token.end) {
			found.append(Probe(
				module: module.clone(), line: number, column: at, word: word.clone()
			))
		}
		at = token.end
	}

	return found
}

// The identifiers written in code, with comments and text literals skipped.
fn probes_of(module, text &String) List[Probe] {
	var found = List[Probe]()
	var scan = Scan(in_block: false, in_text: false)

	for entry in text.split("\n").entries() {
		// A text literal over several lines (`"""`) holds words, not names.
		quotes := entry.value.split("\"\"\"").length() - 1

		if scan.in_text or quotes > 0 {
			if quotes % 2 == 1 { scan.in_text = not scan.in_text }
			continue
		}

		found.extend(line_probes(module, entry.value, entry.index, scan))
	}

	return found
}

fn uri_of(module &String) String {
	name := if module.starts_with("core/") {
		module.slice(5, module.length())
	} else {
		module.slice(0, module.length())
	}
	return f"manuscript-stdlib:///{name}"
}

fn request(id Int, method, uri &String, probe &Probe) String {
	where := (
		"{\"line\":" + f"{probe.line}" + ",\"character\":" + f"{probe.column}" + "}"
	)
	return lsp_frame(
		"{\"jsonrpc\":\"2.0\",\"id\":"
		+ f"{id}"
		+ ",\"method\":\"textDocument/"
		+ method
		+ "\",\"params\":{\"textDocument\":{\"uri\":\""
		+ uri
		+ "\"},\"position\":"
		+ where
		+ "}}"
	)
}

// The id of a reply, when it is a number.
fn reply_id(doc &JsonValue) Int? {
	id := doc.get("id")
	if id == null { return null }

	return id.as_int()
}

// The replies the server wrote, by request id.
fn replies_of(output &Bytes) Map[Int, JsonValue] {
	var replies = Map[Int, JsonValue]()

	for doc in json_frames(output) {
		number := reply_id(doc)
		if number != null { replies.add(number, doc.clone()) }
	}

	return replies
}

// The lines of the bundled module `module`, empty when it cannot be read.
fn source_lines(root, module &String) List[String] {
	for path in [f"{root}/src/stdlib/{module}", f"{root}/src/stdlib/core/{module}"] {
		bytes := read_file(path).wait()
		if bytes.is_error() { continue }

		return (bytes.get().decode_utf8() or "").split("\n").map(line => line.clone())
	}

	return List[String]()
}

// The text of line `at` of the bundled module a `manuscript-stdlib:` URI names; the
// module is read once.
fn line_of(root, uri &String, at UInt, var sources &Map[String, List[String]]) String {
	module := uri.replace("manuscript-stdlib:///", "")
	if sources.get(module) == null {
		sources.add(module.clone(), source_lines(root, module))
	}

	found := sources.get(module)
	if found == null or at >= found.length() { return "" }

	return found[at].clone()
}

fn modules(root &String) List[String] {
	named := args().map(argument => argument.clone())
	if not named.is_empty() { return named }

	// The `*_test.ms` self-tests are not bundled, so no `manuscript-stdlib:` URI names
	// them.
	files := glob(f"{root}/src/stdlib", GlobOptions(patterns: ["**/*.ms"])).get_or([])
	return files.filter(file => not file.path.ends_with("_test.ms")).map(
		file => (file.path.clone())
	)
}

// The number at `path` below `node`, when there is one.
fn number_in(node &JsonValue, path &List[String]) Int? {
	found := node.get_in(path)
	if found == null { return null }

	return found.as_int()
}

// Where a definition lands: the module URI, the line and column, and the text there.
type Landing {
	name, spelled String
	line, column Int
}

// A non-negative `Int` as a `UInt`; a negative one reads as 0.
fn unsigned(value Int) UInt {
	return value.to_uint64() or 0
}

fn landing_of(
	target &JsonValue, root &String, var sources &Map[String, List[String]]
) Landing? {
	line := number_in(target, ["range", "start", "line"])
	from := number_in(target, ["range", "start", "character"])
	to := number_in(target, ["range", "end", "character"])
	uri := target.get("uri")
	if line == null or from == null or to == null or uri == null { return null }
	if line == 0 and from == 0 { return null }

	name := uri.as_string() or ""
	text := line_of(root, name, unsigned(line), sources)
	start := unsigned(from)
	stop := unsigned(to)
	spelled := if start <= stop and stop <= text.length() {
		text.slice(start, stop).clone()
	} else {
		""
	}
	return Landing(name: name.clone(), spelled: spelled, line: line, column: from)
}

// Whether `lines` imports `declared` under the local alias `alias`.
fn is_aliased(lines &List[String], declared, alias &String) Bool {
	needle := f"{declared} as {alias}"
	return lines.any(line => line.contains(needle))
}

// The `WRONG` reports of a definition reply: a jump that lands on other text.
fn wrong_jumps(
	probe &Probe, jump &JsonValue?, root &String, var sources &Map[String, List[String]]
) List[String] {
	var reports = List[String]()
	if jump == null { return reports }

	targets := jump.get("result")
	if targets == null { return reports }

	for target in targets.as_list() or [] {
		landing := landing_of(target, root, sources)
		if landing == null or landing.spelled == probe.word { continue }

		mod_lines := sources.get(probe.module)
		if mod_lines != null and is_aliased(mod_lines, landing.spelled, probe.word) {
			continue
		}

		reports.append(
			f"WRONG {probe.module}:{probe.line + 1}:{probe.column + 1} {probe.word} jumps to {landing.name}:{landing.line + 1}:{landing.column + 1}"
		)
	}

	return reports
}

fn has_hover(hover &JsonValue?) Bool {
	if hover == null { return false }

	result := hover.get("result")
	return result != null and not result.is_null()
}

// The LSP input: initialize, open every module, then a definition and a hover request
// for every probe (ids 2, 3, 4, ... in order).
fn lsp_input(root &String, swept &List[String], probes &List[Probe]) String {
	var out = lsp_frame(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"rootUri\":\"file://"
		+ root
		+ "\",\"capabilities\":{}}}"
	)
	for module in swept {
		out += lsp_frame(
			"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\""
			+ uri_of(module)
			+ "\",\"languageId\":\"manuscript\",\"version\":1,\"text\":\"\"}}}"
		)
	}

	var id = 1

	for probe in probes {
		out += request(id + 1, "definition", uri_of(probe.module), probe)
		out += request(id + 2, "hover", uri_of(probe.module), probe)
		id += 2
	}

	return out
}

// The probes of every module, whose lines are kept in `sources`.
fn load_probes(
	root &String, swept &List[String], var sources &Map[String, List[String]]
) List[Probe] {
	var probes = List[Probe]()

	for module in swept {
		text := (
			read_file(f"{root}/src/stdlib/{module}").wait().get().decode_utf8() or ""
		).clone()
		sources.add(module.clone(), text.split("\n").map(line => line.clone()))
		probes.extend(probes_of(module, text))
	}

	return probes
}

fn main() Int {
	root := working_directory().get().clone()
	swept := modules(root)
	var sources = Map[String, List[String]]()
	probes := load_probes(root, swept, sources)
	finished := run(
		tool_ms(root),
		["lsp"],
		RunOptions(
			input: lsp_input(root, swept, probes).to_bytes(), timeout: seconds(3000)
		),
	).wait()

	if not finished.is_ok() {
		print("lsp-sweep: ms lsp did not run")
		return 1
	}

	replies := replies_of(finished.get().stdout)
	var wrong = List[String]()
	var missing = 0

	for index in 0..probes.length() {
		probe := probes[index].clone()
		slot := (index * 2).to_int() or 0
		wrong.extend(wrong_jumps(probe, replies.get(2 + slot), root, sources))
		if has_hover(replies.get(3 + slot)) { continue }

		missing += 1
		if missing <= shown_limit() {
			print(
				f"NO HOVER {probe.module}:{probe.line + 1}:{probe.column + 1} {probe.word}"
			)
		}
	}

	for report in wrong.take(60) { print(report) }
	print(
		f"lsp-sweep: {probes.length()} identifiers, {wrong.length()} wrong jumps, {missing} without hover (ceiling {ceiling()})"
	)
	if not wrong.is_empty() or missing > ceiling() { return 1 }

	return 0
}
