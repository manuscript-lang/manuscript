// ms: allow_effect std.fs.read

// The standard-library rules of `make repo-check` (tools/repo-check.ms), read from the
// declaration files in src/stdlib/ by their shape, not by a full parse:
//   - option parameters: an exported function never requires a caller to write `Options()`, so a parameter
//     named `options` or `limits` declares a default; a `T?` parameter defaults to `null` on its own
//     (src/stdlib/internal is extern glue);
//   - stream names: no exported type has a method named `next`, `receive`, `feed` or `write_bytes` outside the
//     stream modules, because anything that yields values over time is a ReadStream or WriteStream;
//   - adjacency: the methods of a type follow its declaration or another method of the same type;
//   - boundary externs: an `extern fn` is declared only in the abi files (internal/abi/);
//   - internal externs: every `extern fn` in src/stdlib/internal is named by another standard-library file;
//   - internal exports: every `export` in src/stdlib/internal is named by another standard-library file or a
//     test, so the boundary holds only what crosses it (a name used in its own file is not exported).
// optional-defaults-allowed.txt and stream-names-allowed.txt list what predates a rule;
// they only shrink.
import read_file from "@std/os/fs.ms"

stream_modules := [
	"src/stdlib/io/io.ms", "src/stdlib/io/streams.ms", "src/stdlib/io/steps.ms",
	"src/stdlib/io/forward.ms"
]
banned_methods := ["next", "receive", "feed", "write_bytes"]
type_words := ["type", "enum", "interface", "namespace"]

fn text_of(path &String) String {
	if bytes := read_file(path).wait() {
		return (bytes.decode_utf8() or "").replace("\r\n", "\n")
	}
	return ""
}

fn is_identifier(c &String) Bool {
	return (
		(c >= "a" and c <= "z") or (c >= "A" and c <= "Z") or (c >= "0" and c <= "9")
		or c == "_"
	)
}

// `text` without a leading word of `words` and the space after it, repeated.
fn without_words(text &String, words &List[String]) String {
	var rest = text.clone()
	var again = true

	while again {
		again = false

		for word in words {
			if rest.starts_with(f"{word} ") {
				rest = rest.slice(word.length() + 1, rest.length())
				again = true
			}
		}
	}

	return rest
}

// The identifier at the start of `text`.
fn leading_name(text &String) String {
	var end UInt = 0

	for c in text.chars() {
		if not is_identifier(c) { break }

		end += 1
	}

	return text.slice(0, end)
}

// One declared function: where it sits, who owns it and the text of its parameters.
type Declared {
	line UInt
	exported Bool
	owner, name String
	params List[String]
}

// +1 for an opening bracket, -1 for a closing one, else 0.
fn bracket_delta(c &String) Int {
	if c == "(" or c == "[" or c == "{" { return 1 }
	if c == ")" or c == "]" or c == "}" { return -1 }

	return 0
}

// The text between the parentheses that open `header`, brackets inside it kept.
fn inside_parens(header &String) String {
	open := header.index_of("(")
	if open == null { return "" }

	var depth = 0
	var inner = ""

	for c in header.slice(open, header.length()).chars() {
		before := depth
		depth += bracket_delta(c)
		if before == 1 and depth == 0 { break }

		if before >= 1 { inner = f"{inner}{c}" }
	}

	return inner
}

// The parameters between the parentheses of `header`, split at top-level commas.
fn parameters(header &String) List[String] {
	var found = List[String]()
	var depth = 0
	var current = ""

	for c in inside_parens(header).chars() {
		depth += bracket_delta(c)

		if c == "," and depth == 0 {
			found.append(current.trim().clone())
			current = ""
		} else {
			current = f"{current}{c}"
		}
	}

	if current.trim() != "" { found.append(current.trim().clone()) }
	return found
}

// A function header from the line at `start`, continued over following lines until its
// parentheses close.
fn header_from(lines &List[String], start UInt) String {
	var text = ""
	var depth = 0
	var opened = false
	var at = start

	while at < lines.length() {
		line := lines[at].clone()
		text = f"{text} {line.trim()}"

		for c in line.chars() {
			if c == "(" {
				depth += 1
				opened = true
			} else if c == ")" {
				depth -= 1
			}
		}

		if opened and depth <= 0 { break }

		at += 1
	}

	return text.trim().clone()
}

// Where a function is declared: its line, whether it is exported, and its owner.
type Site {
	line UInt
	exported Bool
	owner String
}

// The declared name `Type.method` or `name` of a header that starts after `fn `.
fn declared_of(site &Site, after_fn, params_from &String) Declared {
	qualified := leading_name(after_fn)
	var owner = site.owner.clone()
	var name = qualified.clone()
	dot := after_fn.index_of(".") or 0

	if site.owner == "" and dot > 0 and dot == qualified.length() {
		owner = qualified.clone()
		name = leading_name(after_fn.slice(dot + 1, after_fn.length()))
	}

	return Declared(
		line: site.line, exported: site.exported, owner: owner, name: name,
		params: parameters(params_from)
	)
}

// The method an interface declares on `line` (one tab in), when it is one.
fn method_of(lines &List[String], at UInt, owner &String, exported Bool) Declared? {
	rest := without_words(lines[at].trim(), ["var", "move"])
	if not rest.starts_with("fn ") { return null }

	site := Site(line: at + 1, exported: exported, owner: owner.clone())
	return declared_of(
		site, rest.slice(3, rest.length()), header_from(lines.clone(), at)
	)
}

// The function a column-0 line declares, `rest` being the line without its modifiers.
fn function_of(lines &List[String], at UInt, exported Bool, rest &String) Declared? {
	if not (lines[at].contains("extern fn ") or rest.starts_with("fn ")) { return null }

	after := without_words(
		rest.slice((rest.index_of("fn ") or 0) + 3, rest.length()), ["var", "move"]
	)
	site := Site(line: at + 1, exported: exported, owner: "")
	return declared_of(site, after, header_from(lines.clone(), at))
}

// Every function a file declares: free and `fn Type.method` at column 0, and the
// methods of its interfaces.
fn declarations(text &String) List[Declared] {
	lines := text.split("\n")
	var found = List[Declared]()
	var interface_name = ""
	var interface_exported = false

	for at in 0..lines.length() {
		line := lines[at].clone()

		if line.starts_with("\t") and interface_name != "" {
			method := method_of(
				lines.clone(), at, interface_name.clone(), interface_exported
			)
			if method != null { found.append(method) }
			continue
		}

		if line == "" or line.starts_with("\t") or line.starts_with("//") { continue }

		interface_name = ""

		exported := line.starts_with("export ")
		rest := without_words(line.clone(), ["export", "opaque", "extern"])

		if rest.starts_with("interface ") {
			interface_name = leading_name(rest.slice(10, rest.length()))
			interface_exported = exported
			continue
		}

		function := function_of(lines.clone(), at, exported, rest)
		if function != null { found.append(function) }
	}

	return found
}

// The names a file declares as types, interfaces or enums, and which of them it
// exports.
fn type_names(text &String, only_exported Bool) List[String] {
	var found = List[String]()

	for line in text.split("\n") {
		if line.starts_with("\t") or line.starts_with("//") { continue }

		exported := line.starts_with("export ")
		if only_exported and not exported { continue }

		rest := without_words(line.clone(), ["export", "opaque", "extern"])
		for word in type_words {
			if rest.starts_with(f"{word} ") {
				found.append(leading_name(rest.slice(word.length() + 1, rest.length())))
			}
		}
	}

	return found
}

// ---- allow lists that only shrink ----

fn allow_list(path &String) List[String] {
	entries := text_of(path).split("\n").filter(
		line => (line != "" and not line.starts_with("//"))
	).map(line => line.trim().clone())
	return entries
}

// Findings not on the allow list, and allow-list lines that no longer match anything.
fn shrinking(allowed, found &List[String], list_path, describe &String) List[String] {
	var issues = found.filter(entry => not allowed.contains(entry)).map(
		entry => f"{entry}: {describe}"
	)
	for entry in allowed {
		if not found.contains(entry) {
			issues.append(
				f"{list_path}: `{entry}` no longer needs an exception; delete the line"
			)
		}
	}
	return issues
}

// ---- the four rules ----

fn param_name(param &String) String {
	for word in param.trim().split(" ") {
		if word == "var" or word == "move" { continue }
		return word.clone()
	}

	return ""
}

fn has_default(param &String) Bool {
	return param.contains(" = ")
}

// Whether a declaration is part of the public surface.
fn is_visible(d &Declared, exported_types &List[String]) Bool {
	if d.owner == "" { return d.exported }
	return exported_types.contains(d.owner)
}

fn optional_defaults(
	path &String, declared &List[Declared], exported_types &List[String]
) List[String] {
	var found = List[String]()

	for d in declared.filter(d => is_visible(d, exported_types)) {
		function := if d.owner == "" { d.name.clone() } else { f"{d.owner}.{d.name}" }

		for param in d.params.filter(param => not has_default(param.clone())) {
			name := param_name(param.clone())
			if name == "options" or name == "limits" {
				found.append(f"{path} {function} {name}")
			}
		}
	}

	return found
}

fn stream_names(
	path &String, declared &List[Declared], exported_types &List[String]
) List[String] {
	var found = List[String]()

	for d in declared {
		if d.owner == "" or d.owner == "Iterator" { continue }
		if not exported_types.contains(d.owner) { continue }

		if banned_methods.contains(d.name) {
			found.append(f"{path} {d.owner}.{d.name}")
		}
	}

	return found
}

// The type, interface or enum a declaration line names, or empty.
fn named_type(rest &String) String {
	for word in type_words {
		if rest.starts_with(f"{word} ") {
			return leading_name(rest.slice(word.length() + 1, rest.length()))
		}
	}
	return ""
}

// Whether a line cannot start a declaration: blank, indented, a comment or a closer.
fn is_inner_line(line &String) Bool {
	if line == "" { return true }

	for start in ["\t", "//", ")", "]", "}"] {
		if line.starts_with(start) { return true }
	}
	return false
}

// The type that a method line `fn Type.name` belongs to, or empty.
fn method_owner(rest &String) String {
	if not rest.starts_with("fn ") { return "" }

	method := without_words(rest, ["fn", "var", "move", "hold"])
	owner := leading_name(method.clone())
	dot := method.index_of(".") or 0
	return if dot > 0 and dot == owner.length() { owner } else { "" }
}

// Methods that do not follow their type or another method of it.
fn adjacency(path, text &String) List[String] {
	var issues = List[String]()
	local := type_names(text, false)
	var previous = ""
	var in_comment = false

	for entry in text.split("\n").entries() {
		line := entry.value.clone()
		was_comment := in_comment or line.starts_with("/*")
		in_comment = was_comment and not line.contains("*/")
		if was_comment or is_inner_line(line) { continue }

		rest := without_words(line.clone(), ["export", "opaque", "extern"])
		named := named_type(rest.clone())

		if named != "" {
			previous = named
			continue
		}

		owner := method_owner(rest)
		if owner != "" and local.contains(owner) and previous != owner {
			issues.append(
				f"{path}:{entry.index + 1}: method of `{owner}` must directly follow `{owner}` or another method of it"
			)
		}
		previous = owner
	}

	return issues
}

fn contains_word(text, word &String) Bool {
	var from UInt = 0

	while from <= text.length() {
		rest := text.slice(from, text.length())
		at := rest.index_of(word)
		if at == null { return false }

		start := from + at
		before := if start > 0 {
			text.slice(start - 1, start)
		} else {
			""
		}
		after := text.slice(start + word.length(), start + word.length() + 1)
		if (
			(before == "" or not is_identifier(before))
			and (after == "" or not is_identifier(after))
		) {
			return true
		}

		from = start + 1
	}

	return false
}

// The names an internal file declares with `extern fn`.
fn extern_names(text &String) List[String] {
	var names = List[String]()

	for line in text.split("\n") {
		rest := without_words(line.trim(), ["export"])
		if rest.starts_with("extern fn ") {
			names.append(leading_name(rest.slice(10, rest.length())))
		}
	}

	return names
}

// Whether `name` is named in a body line of its own file, in another source, or in a
// test.
fn extern_used(name, path &String, sources, tests &Map[String, String]) Bool {
	for other in sources.keys() {
		if other != path and contains_word(sources[other].clone(), name) { return true }
	}

	for body_line in sources[path].split("\n") {
		trimmed := without_words(body_line.trim(), ["export"])
		if (
			not trimmed.starts_with("extern fn ")
			and contains_word(body_line.clone(), name)
		) {
			return true
		}
	}

	return tests.keys().any(file => contains_word(tests[file].clone(), name))
}

// An internal native is live when another standard-library file names it, or a test
// that imports from
// `@std/internal/` does: the test support natives serve the tests themselves.
fn internal_externs(sources, tests &Map[String, String]) List[String] {
	var issues = List[String]()

	for path in sources.keys().filter(
		path => path.starts_with("src/stdlib/internal/")
	) {
		for name in extern_names(sources[path].clone()) {
			if compiler_bound(name.clone(), path.clone()) { continue }
			if extern_used(name.clone(), path.clone(), sources, tests) { continue }

			issues.append(
				f"{path}: `extern fn {name}` is not used by any other standard-library file or test; delete it and its native side"
			)
		}
	}

	return issues
}

// The names an internal file exports, other than natives and methods.
fn exported_names(text &String) List[String] {
	var names = List[String]()

	for line in text.split("\n") {
		if not line.starts_with("export ") { continue }

		rest := without_words(line, ["export", "opaque"])
		if rest.starts_with("extern ") or rest.starts_with("fn move ") { continue }

		if rest.starts_with("fn ") {
			names.append(leading_name(rest.slice(3, rest.length())))
		} else if rest.starts_with("type ") {
			names.append(leading_name(rest.slice(5, rest.length())))
		} else if rest.starts_with("enum ") {
			names.append(leading_name(rest.slice(5, rest.length())))
		} else if rest.contains(" := ") and not rest.contains("(") {
			names.append(leading_name(rest.clone()))
		}
	}

	return names
}

// Whether another standard-library file or a test that imports from `@std/internal/`
// names `name`.
fn named_elsewhere(name, path &String, sources, tests &Map[String, String]) Bool {
	for other in sources.keys() {
		if other != path and contains_word(sources[other].clone(), name) { return true }
	}
	return tests.keys().any(file => contains_word(tests[file].clone(), name))
}

// Whether the compiler, not a source file, lowers or runs the file's exports by name
// (the abi files list what crosses to C; the test runner is called by `ms test`).
fn names_bound_by_compiler(path &String) Bool {
	return (
		path.starts_with("src/stdlib/internal/abi/")
		or path.starts_with("src/stdlib/internal/test/")
	)
}

// An export is live when another standard-library file or a test that imports from
// `@std/internal/` names it.
fn internal_exports(sources, tests &Map[String, String]) List[String] {
	var issues = List[String]()

	for path in sources.keys().filter(
		path => (
			path.starts_with("src/stdlib/internal/")
			and not names_bound_by_compiler(path)
		)
	) {
		for name in exported_names(sources[path].clone()) {
			if name == "" or named_elsewhere(name.clone(), path.clone(), sources, tests) {
				continue
			}

			issues.append(
				f"{path}: `export {name}` is not named by any other standard-library file or test; drop `export`, or delete it if nothing uses it"
			)
		}
	}

	return issues
}

// Whether the compiler, not a source file, names the native: it binds the `msrt_`
// natives to the built-in types' own methods, and writes the call to
// `msstd_embed_bytes` into the programs it embeds files in.
fn compiler_bound(name, path &String) Bool {
	if name == "msstd_embed_bytes" { return true }
	return name.starts_with("msrt_") and path.starts_with("src/stdlib/internal/abi/")
}

// Whether `path` may declare natives: the abi files, the C interop modules (`@std/c`,
// the `c/` bindings and
// `internal/c`).
fn declares_natives(path &String) Bool {
	if path == "src/stdlib/c.ms" { return true }
	if path.starts_with("src/stdlib/internal/abi/") { return true }
	if path.starts_with("src/stdlib/c/") or path.starts_with("src/stdlib/internal/c/") {
		return true
	}

	return false
}

// Every native the standard library calls is declared in `internal/abi/`: the one list
// of what crosses the C boundary.
fn boundary_externs(sources &Map[String, String]) List[String] {
	var issues = List[String]()
	for path in sources.keys().filter(path => not declares_natives(path)) {
		for name in extern_names(sources[path].clone()) {
			issues.append(
				f"{path}: `extern fn {name}` is declared outside the abi files; move it to src/stdlib/internal/abi/ and import it"
			)
		}
	}
	return issues
}

// The standard-library sources and the tests that import `@std/internal/`, by path.
fn read_files(files &List[String], var sources, tests &Map[String, String]) Void {
	for path in files {
		if path.starts_with("src/stdlib/") and path.ends_with(".ms") {
			sources[path.clone()] = text_of(path.clone())
		}

		if path.starts_with("tests/") and path.ends_with(".ms") {
			text := text_of(path.clone())
			if text.contains("@std/internal/") { tests[path.clone()] = text }
		}
	}
}

// Every problem the four rules find in the tracked standard-library declaration files.
export fn stdlib_issues(files &List[String]) List[String] {
	var sources = Map[String, String]()
	var tests = Map[String, String]()
	read_files(files.clone(), sources, tests)

	var optional_found = List[String]()
	var stream_found = List[String]()
	var issues = List[String]()
	if sources.is_empty() {
		issues.append(
			f"no src/stdlib/*.ms file was found among {files.length()} listed files (first: `{(files.first() or "")}`)"
		)
	}

	for path in sources.keys() {
		text := sources[path].clone()
		declared := declarations(text.clone())
		exported_types := type_names(text.clone(), true)
		if not path.starts_with("src/stdlib/internal/") {
			optional_found.extend(optional_defaults(
				path.clone(), declared.clone(), exported_types.clone()
			))
		}
		if not stream_modules.contains(path) {
			stream_found.extend(stream_names(path.clone(), declared, exported_types))
		}
		issues.extend(adjacency(path.clone(), text))
	}

	issues.extend(shrinking(
		allow_list("tools/optional-defaults-allowed.txt"),
		optional_found,
		"tools/optional-defaults-allowed.txt",
		"is an options parameter with no default; add `= Options()` so callers never pass it explicitly",
	))
	issues.extend(shrinking(
		allow_list("tools/stream-names-allowed.txt"),
		stream_found,
		"tools/stream-names-allowed.txt",
		"has a stream-shaped name; return a ReadStream[T] or take a WriteStream[T] instead (see design/proposals/stream-redesign.md)",
	))
	issues.extend(internal_externs(sources, tests))
	issues.extend(internal_exports(sources, tests))
	issues.extend(boundary_externs(sources))
	return issues
}
