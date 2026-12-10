// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run

// Language-server diagnostics parity (`ctest -R lsp_parity`): the editor must show the
// mistakes `ms check` prints. Opens a deterministic sample of the conformance fixtures
// through `ms lsp` and fails when
//   - a diagnostic of `ms check --only types --json` has no diagnostic of the server at the same line and column, or
//   - the server reports a place `ms check` does not, although `ms check` stopped at no syntax or import error
//     (the server keeps checking past those, so it may report more after them).
// MS names the ms to run. Usage: ms run tools/lsp-parity.ms [-- every-nth-file]
import (
	Bytes from "@std/bytes.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	arguments, working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	seconds from "@std/time.ms",

	json_frames, lsp_frame, tool_ms from "./lib.ms",
)

// One in this many fixtures is compared.
fn every() UInt {
	named := arguments()
	if named.is_empty() { return 40 }

	return (named[0].parse_int() or 40).to_uint64() or 40
}

// The `file` URI of an absolute path: a drive path such as `D:/dir` takes the slash
// that makes it a URI path.
fn file_uri(path &String) String {
	if path.starts_with("/") { return f"file://{path}" }
	return f"file:///{path}"
}

fn is_plain(text &String) Bool {
	bytes := text.to_bytes()
	for index in 0..bytes.length() {
		if bytes.get(index) >= 128 or bytes.get(index) == 13 { return false }
	}
	return true
}

// The `line:column` places (by offset) of the diagnostics of
// `ms check --only types --json`, and whether it stopped at a syntax or import error.
type Reference {
	places List[String]
	early Bool
}

// The one-based `line:column` of byte `offset` of `text`, counting a tab as one column
// as the server does.
fn place_of(text &String, offset UInt) String {
	bytes := text.to_bytes()
	var line = 1
	var column = 1

	for index in 0..offset {
		if index >= bytes.length() { break }

		if bytes.get(index) == 10 {
			line += 1
			column = 1
		} else {
			column += 1
		}
	}

	return f"{line}:{column}"
}

// A non-negative `Int` as a `UInt`; a negative one reads as 0.
fn unsigned(value Int) UInt {
	return value.to_uint64() or 0
}

// The place of one diagnostic of `ms check --json` that is in the file at `path`, and
// whether its code is a syntax or import error (MS1xx or MS2xx).
fn reference_place(item &JsonValue, path, source &String) Reference? {
	where := item.get("position")
	code := item.get("code")
	if where == null or code == null { return null }

	offset := where.get("offset")
	named := where.get("file")
	if offset == null or named == null { return null }

	// `ms check` of a project reports the other files too; only this file's problems are compared.
	if not path.ends_with(f"/{named.as_string() or ""}") { return null }

	kind := code.as_string() or ""
	return Reference(
		places: [place_of(source, unsigned(offset.as_int() or 0))],
		early: kind.starts_with("MS1") or kind.starts_with("MS2")
	)
}

fn reference_of(ms, path, source &String) Reference {
	var found = Reference(places: List[String](), early: false)
	finished := run(
		ms, ["check", "--only", "types", path.clone(), "--json"],
		RunOptions(timeout: seconds(60))
	).wait()
	if not finished.is_ok() { return found }

	doc := parse(finished.get().stdout.decode_utf8() or "")
	if not doc.is_ok() { return found }

	list := doc.get().get("diagnostics")
	if list == null { return found }

	for item in list.as_list() or [] {
		one := reference_place(item, path, source)
		if one == null { continue }

		found.places.extend(one.places)
		if one.early { found.early = true }
	}

	return found
}

// The place of a diagnostic of the server as `line:column` (one-based), when the server
// is `manuscript`.
fn published_place(item &JsonValue) String? {
	source := item.get("source")
	if source == null or (source.as_string() or "") != "manuscript" { return null }

	start := item.get_in(["range", "start"])
	if start == null { return null }

	line := start.get("line")
	character := start.get("character")
	if line == null or character == null { return null }

	return f"{(line.as_int() or 0) + 1}:{(character.as_int() or 0) + 1}"
}

fn is_publish(doc &JsonValue) Bool {
	method := doc.get("method")
	return (
		method != null
		and (method.as_string() or "") == "textDocument/publishDiagnostics"
	)
}

// The uri and places of a `publishDiagnostics` message, or null for another message.
fn published_in(doc &JsonValue) Published? {
	if not is_publish(doc) { return null }

	params := doc.get("params")
	if params == null { return null }

	uri := params.get("uri")
	list := params.get("diagnostics")
	if uri == null or list == null { return null }

	var places = List[String]()

	for item in list.as_list() or [] {
		place := published_place(item)
		if place != null { places.append(place.clone()) }
	}

	return Published(uri: (uri.as_string() or "").clone(), places: places)
}

// The diagnostics the server published for each document, as `line:column` places
// (one-based), by uri; the first message of a document wins.
fn published_by(output &Bytes) Map[String, List[String]] {
	var found = Map[String, List[String]]()

	for doc in json_frames(output) {
		message := published_in(doc)
		if message != null and found.get(message.uri) == null {
			found.add(message.uri.clone(), message.places.clone())
		}
	}

	return found
}

// A `publishDiagnostics` message: the document and the places it lists.
type Published {
	uri String
	places List[String]
}

// The fixtures compared: every `every()`th plain-text one, with its text.
fn chosen_fixtures(root &String) List[List[String]] {
	var paths = List[String]()

	for dir in ["lang", "diagnostics", "format"] {
		for found in glob(f"{root}/tests/{dir}", GlobOptions(patterns: ["**/*.ms"])).get_or(
			[]
		) {
			path := f"{dir}/{found.path}"
			if path.contains("/projects/") or path.contains("-fmt.ms") { continue }

			paths.append(f"{root}/tests/{path}")
		}
	}

	paths.sort()

	var chosen = List[List[String]]()
	var index UInt = 0

	while index < paths.length() {
		text := (read_file(paths[index]).wait().get().decode_utf8() or "").clone()
		if is_plain(text.clone()) {
			chosen.append([paths[index].clone(), text])
		}
		index += every()
	}

	return chosen
}

// The messages that open and close every chosen document.
fn lsp_input(root &String, chosen &List[List[String]]) String {
	var parts = List[String]()
	parts.append(lsp_frame(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"rootUri\":\""
		+ file_uri(root)
		+ "\",\"capabilities\":{}}}"
	))

	for entry in chosen {
		encoded := stringify(entry[1].clone())
		quoted := if encoded.is_ok() { encoded.get().clone() } else { "\"\"" }
		uri := file_uri(entry[0].clone())
		parts.append(lsp_frame(
			"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\""
			+ uri
			+ "\",\"languageId\":\"manuscript\",\"version\":1,\"text\":"
			+ quoted
			+ "}}}"
		))
		parts.append(lsp_frame(
			"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\",\"params\":{\"textDocument\":{\"uri\":\""
			+ uri
			+ "\"}}}"
		))
	}

	return parts.join("")
}

// The differences between what `ms check` reports and what the server published for one
// document.
fn differences(name &String, expected &Reference, got &List[String]?) List[String] {
	if got == null { return [f"NO REPLY {name}"] }

	var found = expected.places.filter(place => not got.contains(place)).map(
		place => f"MISSING {name}:{place}"
	)
	if expected.early { return found }

	found.extend(
		got.filter(place => not expected.places.contains(place)).map(
			place => f"EXTRA {name}:{place}"
		)
	)
	return found
}

fn main() Int {
	root := working_directory().get().clone()
	ms := tool_ms(root.clone())
	chosen := chosen_fixtures(root.clone())
	finished := run(
		ms.clone(),
		["lsp"],
		RunOptions(
			input: lsp_input(root.clone(), chosen.clone()).to_bytes(),
			timeout: seconds(600)
		),
	).wait()

	if not finished.is_ok() {
		print("lsp-parity: ms lsp did not run")
		return 1
	}

	published := published_by(finished.get().stdout)
	var failed UInt = 0

	for entry in chosen {
		expected := reference_of(ms.clone(), entry[0].clone(), entry[1].clone())
		found := differences(
			entry[0].clone(), expected, published.get(file_uri(entry[0].clone()))
		)
		for line in found { print(line) }
		failed += found.length()
	}

	print(f"lsp-parity: {chosen.length()} files, {failed} differences")
	if failed > 0 { return 1 }

	return 0
}
