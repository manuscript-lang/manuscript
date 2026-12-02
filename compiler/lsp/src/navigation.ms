// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Go to definition, references, document highlights and prepare-rename over the name
// occurrences of one document (`@tooling/occurrences.ms`).
import (
	dirname, join, normalize from "@std/os/path.ms",

	member_site from "./member_nav.ms",
	json_quote from "./rpc.ms",
	MethodSite, StdIndex from "./std_index.ms",
	standard_library_source, standard_uri from "./stdlib_source.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	Open, text_of_file, uri_of_file, version_of, workspace_files from "./workspace.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_IDENT from "@syntax/token.ms",
	OCC_CASE,
	OCC_FIELD,
	OCC_IMPORT,
	OCC_METHOD,
	OCC_TOP,
	Occurrence,
	find_name,
	import_names,
	occurrences from "@tooling/occurrences.ms",
)

type Index {
	source String
	starts List[Int]
	found List[Occurrence]
}

fn index_of(source String) Index {
	return Index(
		source: source.clone(),
		starts: line_starts(source),
		found: occurrences(parse(0, source), source),
	)
}

fn Index.range(start, end Int) String {
	a := position_at(self.source, self.starts, start)
	b := position_at(self.source, self.starts, end)
	return (
		"{\"start\":{\"line\":"
		+ f"{a.line}"
		+ ",\"character\":"
		+ f"{a.character}"
		+ "},\"end\":{\"line\":"
		+ f"{b.line}"
		+ ",\"character\":"
		+ f"{b.character}"
		+ "}}"
	)
}

// The occurrence the cursor at `position` touches, if any.
fn Index.at(position Position) Occurrence? {
	offset := offset_at(self.source, position, true) or 0

	for item in self.found {
		// Only names tied to a declaration of this module navigate: a built-in type
		// has none, and a use of a member is not tied to the member it names.
		is_member := (
			item.kind == OCC_METHOD
			or item.kind == OCC_FIELD
			or item.kind == OCC_CASE
		)
		if item.def_start < 0 or (is_member and item.start != item.def_start) {
			continue
		}
		if item.start <= offset and offset <= item.end { return item.clone() }
	}

	return null
}

// Every occurrence of the declaration at `def_start`, by position.
fn Index.of(def_start Int, with_declaration Bool) List[Occurrence] {
	var items = self.found.filter(
		o => (
			o.def_start == def_start
			and (with_declaration or o.start != o.def_start)
		)
	)
	items.sort((a, b) => a.start - b.start)
	return items
}

fn location(uri String, o Index, item Occurrence) String {
	return (
		"{\"uri\":"
		+ json_quote(uri)
		+ ",\"range\":"
		+ o.range(item.start, item.end)
		+ "}"
	)
}

// The `textDocument/definition` result.
export fn definition(uri, source String, position Position) String {
	o := index_of(source)
	hit := o.at(position)
	if hit == null { return "null" }

	return (
		"[{\"uri\":"
		+ json_quote(uri)
		+ ",\"range\":"
		+ o.range(hit.def_start, hit.def_end)
		+ "}]"
	)
}

// The `textDocument/references` result.
export fn references(
	uri,
	source String,
	position Position,
	with_declaration Bool,
) String {
	o := index_of(source)
	hit := o.at(position)
	if hit == null { return "null" }

	return (
		"["
		+ o.of(hit.def_start, with_declaration).map(
			item => location(uri, o, item)
		).join(",")
		+ "]"
	)
}

// The `textDocument/documentHighlight` result.
export fn highlights(source String, position Position) String {
	o := index_of(source)
	hit := o.at(position)
	if hit == null { return "null" }

	items := o.of(hit.def_start, true).map(
		item => "{\"range\":" + o.range(item.start, item.end) + ",\"kind\":2}"
	)
	return "[" + items.join(",") + "]"
}

// The `textDocument/prepareRename` result: the range and current name, or `null`.
export fn prepare_rename(source String, position Position) String {
	o := index_of(source)
	hit := o.at(position)
	if hit == null or hit.kind == OCC_IMPORT { return "null" }

	return (
		"{\"range\":"
		+ o.range(hit.start, hit.end)
		+ ",\"placeholder\":"
		+ json_quote(hit.name)
		+ "}"
	)
}

fn is_identifier(name String) Bool {
	tokens := lex(0, name).tokens
	return (
		not tokens.kinds.is_empty()
		and tokens.kinds[0] == TK_IDENT
		and tokens.starts[0] == 0
		and tokens.ends[0].to_int() == name.view_bytes().length()
	)
}

// The `textDocument/rename` result for the name at `position`, or an error with the
// reason it is refused.
export fn rename(
	docs List[Open],
	roots List[String],
	overlay Map[String, String],
	uri String,
	version Int,
	path,
	source String,
	position Position,
	new_name String,
) String! {
	o := index_of(source)
	hit := o.at(position)
	if hit == null {
		return error(Error("select a name that refers to a source declaration"))
	}
	if hit.kind == OCC_IMPORT {
		return error(Error("rename the declaration in the module that defines it"))
	}
	if hit.name == "main" and hit.kind == OCC_TOP {
		return error(
			Error(
				"main is the program entry point; the run command looks it up by name"
			)
		)
	}
	if not is_identifier(new_name) {
		return error(Error("new name must be a Manuscript identifier"))
	}
	if new_name == hit.name { return ok("{\"documentChanges\":[]}") }

	target := target_of(docs, path, source, hit)
	if target != null {
		return rename_everywhere(docs, roots, overlay, target, new_name)
	}
	if find_name(source, 0, new_name) >= 0 {
		return error(
			Error(
				f"{new_name} already occurs in {path}; rename could capture another binding"
			)
		)
	}

	var items = o.of(hit.def_start, true)
	items.sort((a, b) => b.start - a.start)

	edits := items.map(
		item => "{\"range\":" + o.range(
			item.start,
			item.end,
		) + ",\"newText\":" + json_quote(new_name) + "}"
	)
	return ok(
		"{\"documentChanges\":[{\"textDocument\":{\"uri\":" + json_quote(
			uri
		) + f",\"version\":{version}" + "},\"edits\":[" + edits.join(",") + "]}]}"
	)
}

// ---- names that cross files ----

// The declaration a name is tied to, in the module that declares it.
type Target {
	path String
	start Int
	name String
	// A field, method or case: its uses are found by the type of what they are taken
	// from.
	member Bool = false
}

// The module a relative import spec names, from the file at `from`.
export fn spec_path(from, spec String) String? {
	if spec.starts_with("@std/") {
		source := standard_library_source(spec.slice(5, spec.length()))
		if source == null { return null }

		return source.path.clone()
	}

	if not spec.starts_with(
		"."
	) { return null }

	return normalize(join([dirname(from), spec.clone()]))
}

// Whether the declaration written at `start` is exported.
export fn is_exported(source String, start Int) Bool {
	var from = start
	while from > 0 and source.slice(
		from - 1,
		from,
	) != "\n" { from -= 1 }
	return source.slice(from, start).starts_with("export ")
}

// The declaration in another file the name `hit` stands for: an exported declaration
// of this file, or what an import names.
fn target_of(docs List[Open], path, source String, hit Occurrence) Target? {
	is_member := hit.kind == OCC_METHOD or hit.kind == OCC_FIELD or hit.kind == OCC_CASE
	if is_member and hit.start == hit.def_start {
		return Target(
			path: path.clone(),
			start: hit.def_start,
			name: hit.name.clone(),
			member: true,
		)
	}
	if hit.kind == OCC_TOP and is_exported(source, hit.def_start) {
		return Target(path: path.clone(), start: hit.def_start, name: hit.name.clone())
	}
	if hit.kind != OCC_IMPORT { return null }

	ast := parse(0, source)

	for item in import_names(ast, source) {
		if item.local_start != hit.def_start { continue }

		module := spec_path(path, item.spec)
		if module == null { return null }

		text := text_of_file(docs, module)
		if text == null { return null }

		declared := parse(0, text)

		for decl in declared.decls {
			if declared.lhs(decl) == 0 { continue }
			if declared.strings.get(
				declared.lhs(decl)
			) != item.orig { continue }

			at := find_name(text, declared.span(decl).start.to_int(), item.orig)
			if at >= 0 {
				return Target(path: module.clone(), start: at, name: item.orig.clone())
			}
		}
	}

	return null
}

// One occurrence of the target, in one file.
type Site {
	path String
	line, character, end, start Int
}

fn place(path, text String, item Occurrence) Site {
	starts := line_starts(text)
	a := position_at(text, starts, item.start)
	b := position_at(text, starts, item.end)
	return Site(
		path: path.clone(),
		line: a.line,
		character: a.character,
		end: b.character,
		start: item.start,
	)
}

// Every occurrence of `target` in the workspace.
fn sites_of(
	docs List[Open],
	roots List[String],
	overlay Map[String, String],
	target Target,
	with_declaration Bool,
) List[Site] {
	var out = List[Site]()
	var paths = workspace_files(docs, roots)
	if not paths.contains(target.path) {
		paths.append(target.path.clone())
	}

	for file in paths {
		text := text_of_file(docs, file)
		if text == null or not text.contains(target.name) { continue }

		ast := parse(0, text)
		found := occurrences(ast, text)

		if file == target.path {
			for item in found {
				if item.def_start != target.start { continue }
				if not with_declaration and item.start == item.def_start { continue }

				out.append(place(file, text, item))
			}
		}

		if target.member {
			out.extend(member_uses(file, text, overlay, target, out))
		}
		if file == target.path { continue }

		for imported in import_names(ast, text) {
			if imported.orig != target.name { continue }
			if spec_path(file, imported.spec) != target.path { continue }

			for item in found {
				if item.def_start != imported.local_start { continue }

				out.append(place(file, text, item))
			}
		}
	}

	return out
}

// The uses of the member `target` written as `value.name` in `text`, which resolve to
// it, without those `known` already has.
fn member_uses(
	file,
	text String,
	overlay Map[String, String],
	target Target,
	known List[Site],
) List[Site] {
	var out = List[Site]()
	needle := "." + target.name
	var from = 0

	while from < text.length() {
		found := text.slice(from, text.length()).index_of(needle)
		if found == null { break }

		at := from + found + 1
		from = at

		stop := at + target.name.length()
		if stop < text.length() and is_word_byte(text.view_bytes().get(stop)) { continue }

		duplicate := known.any(k => k.path == file and k.start == at)
		if duplicate { continue }

		declared := member_site(file, text, overlay, at)
		if declared == null or declared.path != target.path { continue }
		if declared.start != target.start { continue }

		out.append(
			place(
				file,
				text,
				Occurrence(
					start: at,
					end: stop,
					name: target.name.clone(),
					def_start: target.start,
					def_end: target.start + target.name.length(),
					kind: OCC_METHOD,
				),
			)
		)
	}

	return out
}

fn site_json(docs List[Open], item Site) String {
	return (
		"{\"uri\":"
		+ json_quote(uri_of_file(docs, item.path))
		+ ",\"range\":{\"start\":{\"line\":"
		+ f"{item.line},\"character\":{item.character}"
		+ "},\"end\":{\"line\":"
		+ f"{item.line},\"character\":{item.end}"
		+ "}}}"
	)
}

// The references of the name at `position` across the workspace, or `null` when it does
// not cross files.
export fn cross_references(
	docs List[Open],
	roots List[String],
	overlay Map[String, String],
	path,
	source String,
	position Position,
	with_declaration Bool,
) String? {
	o := index_of(source)
	hit := o.at(position)
	if hit == null { return null }

	target := target_of(docs, path, source, hit)
	if target == null { return null }

	var sites = sites_of(docs, roots, overlay, target, with_declaration)
	sites.sort(
		(a, b) => if a.line != b.line {
			a.line - b.line
		} else if a.character != b.character {
			a.character - b.character
		} else if a.path != b.path {
			if a.path < b.path { -1 } else { 1 } } else {
			0
		}
	)
	return "[" + sites.map(s => site_json(docs, s)).join(",") + "]"
}

// The declaration an imported name stands for, in its own module, or `null`.
export fn cross_definition(
	docs List[Open],
	path,
	source String,
	position Position,
) String? {
	o := index_of(source)
	hit := o.at(position)
	if hit == null or hit.kind != OCC_IMPORT { return null }

	target := target_of(docs, path, source, hit)
	if target == null { return null }

	text := text_of_file(docs, target.path)
	if text == null { return null }

	site := place(
		target.path,
		text,
		Occurrence(
			start: target.start,
			end: target.start + target.name.length(),
			name: target.name.clone(),
			def_start: target.start,
			def_end: target.start + target.name.length(),
			kind: OCC_TOP,
		),
	)
	return "[" + site_json(docs, site) + "]"
}

// The edits that rename `target` in every workspace file, one entry per file in path
// order, later text first within a file.
fn rename_everywhere(
	docs List[Open],
	roots List[String],
	overlay Map[String, String],
	target Target,
	new_name String,
) String! {
	var sites = sites_of(docs, roots, overlay, target, true)
	sites.sort(
		(a, b) => if a.path != b.path {
			if a.path < b.path { -1 } else { 1 } } else if a.line != b.line {
			b.line - a.line
		} else {
			b.character - a.character
		}
	)

	var entries = List[String]()
	var at = 0

	while at < sites.length() {
		file := sites[at].path.clone()
		text := text_of_file(docs, file) or ""
		if find_name(text, 0, new_name) >= 0 {
			return error(
				Error(
					f"{new_name} already occurs in {file}; rename could capture another binding"
				)
			)
		}

		var edits = List[String]()

		while at < sites.length() and sites[at].path == file {
			item := sites[at]
			edits.append(
				"{\"range\":{\"start\":{\"line\":"
				+ f"{item.line},\"character\":{item.character}"
				+ "},\"end\":{\"line\":"
				+ f"{item.line},\"character\":{item.end}"
				+ "}},\"newText\":"
				+ json_quote(new_name)
				+ "}"
			)
			at += 1
		}

		version := version_of(docs, file)
		entries.append(
			"{\"textDocument\":{\"uri\":" + json_quote(
				uri_of_file(docs, file)
			) + ",\"version\":" + (
				if version < 0 { "null" } else { f"{version}" }
			) + "},\"edits\":[" + edits.join(",") + "]}"
		)
	}

	return ok("{\"documentChanges\":[" + entries.join(",") + "]}")
}

fn std_site(std StdIndex, name String) MethodSite? {
	for key in [f"fn {name}", f"type {name}"] {
		found := std.methods.get(key)
		if found != null { return found.clone() }
	}

	return null
}

fn is_word_byte(b UInt8) Bool {
	return (
		(b >= 48 and b <= 57)
		or (b >= 65 and b <= 90)
		or (b >= 97 and b <= 122)
		or b == 95
	)
}

// The declaration in a bundled module of the prelude name written at `position`: a
// function or type every program has without importing it.
export fn std_definition(std StdIndex, source String, position Position) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	hit := index_of(source).at(position)
	if hit != null and hit.def_start >= 0 { return null }

	bytes := source.view_bytes()
	var start = offset
	var end = offset
	while start > 0 and is_word_byte(bytes.get(start - 1)) { start -= 1 }
	while end < bytes.length() and is_word_byte(bytes.get(end)) { end += 1 }
	if start == end { return null }

	name := source.slice(start, end).clone()
	site := std_site(std, name)
	if site == null { return null }

	text := text_of_file([], site.path)
	uri := standard_uri(site.path)
	if text == null or uri == null { return null }

	return (
		"["
		+ site_json_at(
			uri,
			text,
			site.name_start,
			site.name_start + name.length(),
		)
		+ "]"
	)
}

export fn site_json_at(uri, text String, start, end Int) String {
	starts := line_starts(text)
	a := position_at(text, starts, start)
	b := position_at(text, starts, end)
	return (
		"{\"uri\":"
		+ json_quote(uri)
		+ ",\"range\":{\"start\":{\"line\":"
		+ f"{a.line},\"character\":{a.character}"
		+ "},\"end\":{\"line\":"
		+ f"{b.line},\"character\":{b.character}"
		+ "}}}"
	)
}
