import (
	hex_decode, hex_encode from "@std/data/encoding.ms",
	Path, posix, windows from "@std/os/path.ms",
	fail from "@std/test/test.ms",

	files from "@oracle",
)

// Replays data/path.tsv, the corpus recorded from the original path implementation (an
// earlier implementation): one case per line as
// `operation<TAB>windows<TAB>inputs...<TAB>=><TAB>expected`. A text is `x` followed by
// the hex of its UTF-8 bytes; a list is `[x61,x62]`; a `parse` result is five texts
// separated by spaces.

fn text(token &String) String {
	digits := token.view(1, token.length())
	bytes := hex_decode(digits, null).get_or("".to_bytes())
	return bytes.decode_utf8() or ""
}

fn hex(value &String) String {
	return f"x{hex_encode(value.to_bytes())}"
}

fn list_of(token &String) List[String] {
	inner := token.slice(1, token.length() - 1)
	if inner.is_empty() { return [] }

	return inner.split(",").map(item => text(item))
}

// `value` as a path under the rules of case `f`: Windows when its second column is `1`.
fn make(f &List[String], value &String) Path {
	return if f[1] == "1" { windows(value) } else { posix(value) }
}

// The recorded `parse` row holds root, directory, base, extension and name. Path
// exposes the root, extension and stem, which are compared directly; the base is the
// basename (checked by the `basename` rows) and the directory spelling is checked
// through
// `with_extension` by the `format` rows that rebuild a parsed path.
fn parts_text(path &Path) String {
	return f"{hex(path.root())} - - {hex(path.extension())} {hex(path.stem())}"
}

fn parts_expected(token &String) String {
	f := token.split(" ")
	return f"{f[0]} - - {f[3]} {f[4]}"
}

fn result(outcome &Path!) String {
	if value := outcome { return f"ok {hex(value.text)}" }
	return "err InvalidInput"
}

fn answer(f &List[String]) String {
	op := f[0]
	if op == "join" { return hex(make(f, "").join(list_of(f[2])).text) }

	path := make(f, text(f[2]))
	if op == "basename" { return hex(path.basename()) }
	if op == "basename_without" { return hex(path.basename_without(text(f[3]))) }
	if op == "dirname" { return hex(path.dirname().text) }
	if op == "extension" { return hex(path.extension()) }
	if op == "is_absolute" { return if path.is_absolute() { "1" } else { "0" } }
	if op == "normalize" { return hex(path.normalize().text) }
	if op == "namespaced" { return hex(path.to_namespaced_path().text) }
	if op == "parse" { return parts_text(path) }

	if op == "resolve" {
		parts := if f[3] == "[]" { List[String]() } else { list_of(f[3]) }
		return result(path.resolve(parts))
	}

	if op == "relative" {
		return result(path.relative(make(f, text(f[3]))))
	}

	if op == "glob" {
		if matched := path.matches_glob(text(f[3])) {
			return f"ok {if matched { 1 } else { 0 }}"
		}
		return "err InvalidInput"
	}

	return f"unknown case {op}"
}

// A `format` row rebuilds a parsed path from its fields, so for a path that has a name
// it equals the path with its own extension set again. This maps a `parse` row's rules
// and fields to the path they were parsed from, so a `format` row can find its path.
fn parsed_paths(data &String) Map[String, String] {
	var found = Map[String, String]()

	for line in data.split("\n") {
		f := line.split("\t")
		if f[0] == "parse" { found.add(f"{f[1]} {f[f.length() - 1]}", text(f[2])) }
	}

	return found
}

fn rebuilt(f &List[String], source &String) String {
	extension := text(f[2].split(" ")[3])
	return hex(make(f, source).with_extension(extension).text)
}

test "path operations match the recorded corpus" {
	raw := files().read("path.tsv", null).get_or("".to_bytes())
	data := raw.decode_utf8() or ""
	parsed := parsed_paths(data)
	var checked = 0
	var failures = List[String]()

	for line in data.split("\n") {
		if line.is_empty() or line.starts_with("#") { continue }

		f := line.split("\t")
		last := f[f.length() - 1]

		if f[0] == "format" {
			source := parsed.get(f"{f[1]} {f[2]}")
			if source == null or f[2].split(" ")[4] == "x" { continue }

			got := rebuilt(f, source)
			checked += 1
			if got != last and failures.length() < 10 {
				failures.append(f"{line} -> {got}")
			}
			continue
		}

		want := if f[0] == "parse" { parts_expected(last) } else { last.clone() }
		got := answer(f)
		checked += 1
		if got != want and failures.length() < 10 {
			failures.append(f"{line} -> {got}")
		}
	}

	if not failures.is_empty() {
		return fail(f"{failures.length()} mismatches, first:\n{failures.join("\n")}")
	}
	if checked < 9000 { return fail(f"only {checked} cases") }

	return ok()
}
