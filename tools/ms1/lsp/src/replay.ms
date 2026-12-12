// ms: allow_effect std.system.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// Replays a recorded language-server session (tests/lsp/<case>/requests.jsonl) against
// a `Server` in process and compares what it sends with expected.jsonl, as
// cmake/LspSession.cmake does for `ms lsp`.
import (
	JsonValue, parse, stringify from "@std/data/json.ms",
	read_file from "@std/os/fs.ms",

	server_new from "./server.ms",
	standard_library_source from "./stdlib_source.ms",
)

// What a replay produced next to what was recorded, one message per line.
export type Replay {
	actual, expected List[String]
	failed String = ""
}

fn Replay.matches() Bool => self.failed == "" and self.actual == self.expected

// Whether the two sides agree once the code and message of every diagnostic are set
// aside: the places a diagnostic is reported at, and every other message, are the same.
// The self-hosted checker words its findings its own way until its messages are aligned
// with the recorded ones.
fn Replay.matches_places() Bool {
	if self.failed != "" or self.actual.length() != self.expected.length() {
		return false
	}

	for i in 0..self.actual.length().to_int_wrapping() {
		if blanked(self.actual[i]) != blanked(self.expected[i]) { return false }
	}
	return true
}

fn blanked(line &String) String {
	parsed := parse(line)
	if parsed.is_error() { return line.clone() }

	return stringify(blank(parsed.get())).get_or(line.clone())
}

// `value` with the `code` and `message` of every diagnostic (an object with a range and a severity) emptied.
fn blank(value &JsonValue) JsonValue {
	// ms#7574: clone until match on a narrowed optional compiles.
	match value.clone() {
		ArrayValue(items) => return JsonValue.ArrayValue(items.map(item => blank(item)))
		ObjectValue(members) => {
			is_error := (
				members.contains("code") and members.contains("message")
				and not members.contains("range")
			)
			is_diagnostic := (
				is_error or (members.contains("range") and members.contains("severity"))
			)
			var out = Map[String, JsonValue]()

			for key in members.keys() {
				kept := members.get(key) or JsonValue.Null

				if is_diagnostic and (key == "code" or key == "message") {
					out.add(key.clone(), JsonValue.StringValue(""))
				} else {
					out.add(key.clone(), blank(kept))
				}
			}

			return JsonValue.ObjectValue(out)
		}
		_ => return value.clone()
	}
}

fn lines_of(path &String) List[String]? {
	raw := read_file(path).wait()
	if raw.is_error() { return null }

	text := raw.get().decode_utf8()
	if text == null { return null }

	return text.split("\n").filter(line => not line.trim().is_empty()).map(
		line => resolve_lines(line)
	)
}

// The 0-based line of `needle` in the bundled module `name`, plus `extra`.
fn stdlib_line(name, needle &String, extra Int) Int? {
	source := standard_library_source(name)
	if source == null { return null }

	at := source.text.index_of(needle)
	if at == null { return null }

	return (source.text.slice(0, at).split("\n").length() - 1).to_int_wrapping() + extra
}

// `text` with every `@LINE:<module>|<text>@` (optionally `|<n>` before the last `@`)
// replaced by the line that text starts on in the bundled module.
fn resolve_lines(text &String) String {
	var out = text.clone()

	while true {
		open := out.index_of("@LINE:")
		if open == null { break }

		close := out.slice(open + 6, out.length()).index_of("@")
		if close == null { break }

		token := out.slice(open, open + 6 + close + 1).clone()
		parts := out.slice(open + 6, open + 6 + close).split("|")
		extra := if parts.length() > 2 { parts[2].parse_int() or 0 } else { 0 }
		line := stdlib_line(
			parts[0], if parts.length() > 1 { parts[1].clone() } else { "" }, extra
		)
		out = out.replace(token, f"{line or -1}")
	}

	return out
}

fn root_uri(root &String) String => "file://" + root

// Runs the case in directory `root` and reports the messages the server sent.
export fn replay(root, version &String) Replay {
	requests := lines_of(root + "/requests.jsonl")
	expected := lines_of(root + "/expected.jsonl")
	if requests == null or expected == null {
		return Replay(actual: [], expected: [], failed: "cannot read the case files")
	}

	var server = server_new(version)
	var actual = List[String]()

	for i in 0..requests.length().to_int_wrapping() {
		body := requests[i].replace("$ROOT_URI", root_uri(root)).replace("$ROOT", root)
		var next String? = null
		if i + 1 < requests.length().to_int_wrapping() {
			next = requests[i + 1].replace("$ROOT_URI", root_uri(root)).replace(
				"$ROOT", root
			)
		}

		out := server.handle(body, next)
		for message in out.messages {
			actual.append(
				message.replace(root_uri(root), "$ROOT_URI").replace(
					root, "$ROOT"
				)
			)
		}
		if out.status >= 0 { break }
	}

	return Replay(actual: actual, expected: expected)
}

// Whether the replay of `root` sent exactly the recorded messages.
export fn replays(root, version &String) Bool => replay(root, version).matches()

// Whether the replay of `root` sent the recorded messages, leaving the code and message
// of each diagnostic aside.
export fn replays_places(root, version &String) Bool {
	return replay(root, version).matches_places()
}
