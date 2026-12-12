// Edits to ms.toml for `ms add` and `ms remove`. They change the dependency tables and
// keep every comment and the formatting of the rest of the file: whole lines are
// inserted or removed. A comment or blank line belongs to the item that follows it, so
// removing an item removes the notes written above it.
import (
	parse from "@std/data/toml.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	SourceKind from "./package_manifest.ms",
)

// The dependency `name = { url = ..., <kind> = <pin> }` to add.
export type DependencyEdit {
	name, url String
	kind SourceKind
	// The tag, the commit or the version requirement.
	pin String
}

// The lines of one table: its header, the lines each entry starts at and the line
// ranges that belong to each item.
type Items {
	header Int
	keys List[String]
	// keys + 2 entries: bound[0] is the header start, bound[i] is entry i - 1 start,
	// the last is the end.
	bound List[Int]
	starts List[Int]
}

fn blank_or_comment(line &String) Bool {
	trimmed := line.trim_chars(" \t")
	return trimmed.is_empty() or trimmed.starts_with("#")
}

// The first line of the notes directly above `line`, no earlier than `floor`.
fn prefix_start(lines &List[String], line, floor Int) Int {
	var at = line
	while at > floor and blank_or_comment(lines[at - 1]) { at -= 1 }
	return at
}

// The name of the table a header line opens, or null for any other line.
fn header_name(line &String) String? {
	trimmed := line.trim_chars(" \t")
	if not trimmed.starts_with("[") { return null }
	if trimmed.starts_with("[[") { return "[[" }

	close := trimmed.index_of("]")
	if close == null { return null }

	return trimmed.slice(1, close).trim_chars(" \t")
}

// The key an entry line starts, or null for any other line.
fn key_of(line &String) String? {
	trimmed := line.trim_chars(" \t")
	if trimmed.is_empty() or trimmed.starts_with("#") or trimmed.starts_with("[") {
		return null
	}

	if trimmed.starts_with("\"") {
		var i = 1

		while i < trimmed.length().to_int_wrapping() {
			c := trimmed.slice(i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping())

			if c == "\\" {
				i += 2
				continue
			}

			if c == "\"" { break }

			i += 1
		}

		if i >= trimmed.length().to_int_wrapping() { return null }

		rest := trimmed.slice(
			(i + 1).to_uint64_wrapping(), trimmed.length()
		).trim_chars(" \t")
		if not rest.starts_with("=") { return null }

		return trimmed.slice(1, i.to_uint64_wrapping()).replace("\\\"", "\"").replace(
			"\\\\", "\\"
		)
	}

	eq := trimmed.index_of("=")
	if eq == null { return null }

	key := trimmed.slice(0, eq).trim_chars(" \t")
	if key.is_empty() or key.contains_any(" \t\"[]{},") { return null }

	return key
}

fn find_header(lines &List[String], name &String) Int? {
	for i in 0..lines.length().to_int_wrapping() {
		if header_name(lines[i]) == name { return i }
	}
	return null
}

// The line ranges of the table `name`, or null when the table is missing.
fn table_items(lines &List[String], name &String) Items? {
	header := find_header(lines, name)
	if header == null { return null }

	var end = lines.length()
	var next = header + 1
	while next < lines.length().to_int_wrapping() and header_name(lines[next]) == null {
		next += 1
	}

	if next < lines.length().to_int_wrapping() {
		end = prefix_start(lines, next, header + 1).to_uint64_wrapping()
	} else {
		while end.to_int_wrapping() > header + 1 and blank_or_comment(lines[end - 1]) {
			end -= 1
		}
	}

	var keys = List[String]()
	var starts = List[Int]()
	var bound = [prefix_start(lines, header, 0)]

	for line in (header + 1)..next {
		key := key_of(lines[line])
		if key == null { continue }

		keys.append(key.clone())
		starts.append(line)
		bound.append(prefix_start(lines, line, bound[bound.length() - 1] + 1))
	}

	bound.append(end.to_int_wrapping())
	return Items(header, keys, bound, starts)
}

fn key_index(items &Items, key &String) Int? {
	for k in 0..items.keys.length().to_int_wrapping() {
		if items.keys[k] == key { return k + 1 }
	}
	return null
}

fn quoted(
	text &String
) String => f"\"{text.replace("\\", "\\\\").replace("\"", "\\\"")}\""

fn joined(lines &List[String], from, to Int) String {
	var out = ""
	for i in from..to {
		out = f"{out}{lines[i]}\n"
	}
	return out
}

// The text with `with` inserted before line `at`.
fn insert_lines(lines &List[String], at Int, with &String) String {
	return f"{joined(lines, 0, at)}{with}{joined(lines, at, lines.length().to_int_wrapping())}"
}

// The text with lines [from, to) replaced by `with`.
fn replace_lines(lines &List[String], from, to Int, with &String) String {
	return f"{joined(lines, 0, from)}{with}{joined(lines, to, lines.length().to_int_wrapping())}"
}

// The text with `entry` added to table `name`, creating the table when it is missing.
fn add_entry(lines &List[String], name, entry &String) String {
	items := table_items(lines, name)
	if items != null {
		return insert_lines(lines, items.bound[items.bound.length() - 1], entry)
	}

	body := joined(lines, 0, lines.length().to_int_wrapping())
	gap := if body.is_empty() { "" } else { "\n" }
	return f"{body}{gap}[{name}]\n{entry}"
}

fn entry_text(name, value &String) String => f"{quoted(name)} = {value}\n"

// Whether `key` is a valid package name: `@` and letters, digits and underscores.
fn valid_alias(key &String) Bool {
	if key.length() < 2 or not key.starts_with("@") { return false }

	bytes := key.view_bytes()

	for i in 1..bytes.length().to_int_wrapping() {
		c := bytes.get(i.to_uint64_wrapping()).to_int()
		letter := (c >= 65 and c <= 90) or (c >= 97 and c <= 122) or c == 95
		digit := c >= 48 and c <= 57
		if not letter and not (i > 1 and digit) { return false }
	}

	return true
}

// The name `ms add` gives a repository URL: its last path segment without `.git` and
// without a leading `ms-`, so `https://github.com/acme/ms-pg.git` is `@pg`. Null when
// that is not a valid name.
export fn default_name(url &String) String? {
	var trimmed = url.clone()
	while trimmed.ends_with("/") {
		trimmed = trimmed.slice(0, trimmed.length() - 1)
	}

	var start = trimmed.length()

	while start > 0 {
		c := trimmed.slice(start - 1, start)
		if c == "/" or c == ":" { break }

		start -= 1
	}

	var base = trimmed.slice(start, trimmed.length())
	if base.ends_with(".git") {
		base = base.slice(0, base.length() - 4)
	}
	if base.starts_with("ms-") {
		base = base.slice(3, base.length())
	}

	name := f"@{base.replace("-", "_")}"
	return if valid_alias(name) { name } else { null }
}

fn kind_key(kind SourceKind) String {
	if kind == SourceKind.Tag { return "tag" }
	if kind == SourceKind.Sha { return "sha" }

	return "version"
}

// A manifest as lines with LF endings, and whether it used CRLF.
type Document {
	lines List[String]
	crlf Bool
}

fn read_document(text &String) Document! {
	var body = text.clone()
	if body.starts_with("\u{FEFF}") {
		body = body.slice(3, body.length())
	}

	crlf := body.contains("\r\n")
	body = body.replace("\r\n", "\n")

	parsed := parse(body.clone())
	if parsed.is_error() {
		return error(Error(f"ms.toml is not valid TOML: {parsed.err().message}"))
	}

	var lines = body.split("\n").clone()
	if not lines.is_empty() and lines[lines.length() - 1].is_empty() {
		lines = lines.slice(0, lines.length() - 1)?.clone()
	}
	return ok(Document(lines, crlf))
}

fn restored(edited &String, crlf Bool) String => if crlf {
	edited.replace("\n", "\r\n")
} else {
	edited.clone()
}

// `text` with the dependency under `[dependencies]`.
export fn add_dependency(text &String, dependency &DependencyEdit) String! {
	document := read_document(text)?
	items := table_items(document.lines.clone(), "dependencies")
	if items != null and key_index(items.clone(), dependency.name) != null {
		return error(Error(
			f"{dependency.name} is already in [dependencies]; run `ms remove {dependency.name}` first, or edit its entry"
		))
	}

	value := f"\{ url = {quoted(dependency.url)}, {kind_key(dependency.kind)} = {quoted(dependency.pin)} \}"
	edited := add_entry(
		document.lines.clone(), "dependencies", entry_text(dependency.name, value)
	)
	return ok(restored(edited, document.crlf))
}

// `text` allowing `name` the `effects` it declares, under `[effects]`.
export fn allow_effects(text, name &String, effects &List[String]) String! {
	document := read_document(text)?
	value := f"[{effects.map(effect => quoted(effect)).join(", ")}]"
	entry := entry_text(name, value)
	items := table_items(document.lines.clone(), "effects")

	if items != null {
		existing := key_index(items.clone(), name)

		if existing != null {
			edited := replace_lines(
				document.lines.clone(), items.starts[existing - 1],
				items.bound[existing + 1], entry
			)
			return ok(restored(edited, document.crlf))
		}
	}

	return ok(
		restored(
			add_entry(document.lines.clone(), "effects", entry), document.crlf
		)
	)
}

// Marks the lines of `name` in table `table_name` to drop, when it is there; the table
// goes too when that empties it.
fn mark_removal(
	lines &List[String], table_name, name &String, var drop &List[Bool]
) Bool {
	items := table_items(lines, table_name)
	if items == null { return false }

	key := key_index(items.clone(), name)
	if key == null { return false }

	from := if items.keys.length() == 1 { items.bound[0] } else { items.bound[key] }
	to := if items.keys.length() == 1 { items.bound[2] } else { items.bound[key + 1] }
	for line in from..to {
		drop[line.to_uint64_wrapping()] = true
	}
	return true
}

// `text` without `name` in `[dependencies]` and `[effects]`; an error when it was not a
// dependency.
export fn remove_dependency(text, name &String) String! {
	document := read_document(text)?
	var drop = document.lines.map(line => false)
	if not mark_removal(document.lines.clone(), "dependencies", name, drop) {
		return error(Error(f"{name} is not in [dependencies]"))
	}

	void mark_removal(document.lines.clone(), "effects", name, drop)

	var kept = ""
	for i in 0..document.lines.length().to_int_wrapping() {
		if not drop[i] { kept = f"{kept}{document.lines[i]}\n" }
	}
	return ok(restored(kept, document.crlf))
}

PROJECT := "[project]\nname = \"app\"\nsource = \"src\"\n"

test "default names drop the extension and a leading ms-" {
	expect_equal(default_name("https://github.com/acme/ms-pg.git") or "", "@pg")?
	expect_equal(default_name("https://github.com/acme/wire/") or "", "@wire")?
	expect_equal(default_name("https://github.com/acme/my-lib") or "", "@my_lib")?
	expect_true(default_name("https://github.com/acme/1bad") == null)?
}

test "a dependency is added under a new or an existing table" {
	pin := DependencyEdit(
		"@pg", "https://github.com/acme/pg.git", SourceKind.Version, "1.0"
	)
	fresh := add_dependency(PROJECT, pin.clone())?
	expect_equal(
		fresh,
		f"{PROJECT}\n[dependencies]\n\"@pg\" = \{ url = \"https://github.com/acme/pg.git\", version = \"1.0\" \}\n",
	)?

	again := add_dependency(
		fresh,
		DependencyEdit(
			"@wire", "https://github.com/acme/wire.git", SourceKind.Tag, "v2.0.0"
		),
	)?
	expect_true(again.contains(
		"\"@wire\" = { url = \"https://github.com/acme/wire.git\", tag = \"v2.0.0\" }\n"
	))?
	expect_true(add_dependency(fresh, pin).is_error())?
}

test "removing a dependency drops its notes and an emptied table" {
	text := f"{PROJECT}\n# the database\n[dependencies]\n# pg client\n\"@pg\" = \{ url = \"https://github.com/acme/pg.git\", version = \"1.0\" \}\n\n[effects]\n\"@pg\" = [\"std.net.*\"]\n"
	removed := remove_dependency(text, "@pg")?
	expect_equal(removed, PROJECT)?
	expect_true(remove_dependency(PROJECT, "@pg").is_error())?
}

test "allowing effects adds or replaces the entry" {
	text := f"{PROJECT}\n[dependencies]\n\"@pg\" = \{ url = \"https://github.com/acme/pg.git\", version = \"1.0\" \}\n"
	allowed := allow_effects(text, "@pg", ["std.net.*"])?
	expect_true(allowed.ends_with("\n[effects]\n\"@pg\" = [\"std.net.*\"]\n"))?

	replaced := allow_effects(allowed, "@pg", ["std.fs.read", "std.net.*"])?
	expect_true(replaced.ends_with("\"@pg\" = [\"std.fs.read\", \"std.net.*\"]\n"))?
	expect_equal(replaced.split("[effects]").length(), 2)?
}
