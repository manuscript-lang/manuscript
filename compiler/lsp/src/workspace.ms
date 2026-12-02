// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// The files of a project and `workspace/symbol`.
import (
	GlobOptions, glob, read_file from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",

	json_quote from "./rpc.ms",
	receiver_of from "./std_index.ms",
	standard_uri from "./stdlib_source.ms",
	line_starts, position_at from "./text.ms",
	path_to_uri from "./uri.ms",
	find_enclosing_manifest from "@project/manifest.ms",
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	find_name from "@tooling/occurrences.ms",
)

// A document the editor has open.
export type Open {
	path, uri, text String
	version Int = -1
}

// The text of the file at `path`: the open document's, else the file's.
export fn text_of_file(docs List[Open], path String) String? {
	for doc in docs {
		if doc.path == path { return doc.text.clone() }
	}

	raw := read_file(path).wait()
	if raw.is_error() { return null }

	return raw.get().into_string()
}

// The uri of the file at `path`: the open document's, else the file uri.
export fn uri_of_file(docs List[Open], path String) String {
	for doc in docs {
		if doc.path == path { return doc.uri.clone() }
	}
	return standard_uri(path) or path_to_uri(path)
}

// The version of the open document at `path`, or -1 when it is not open.
export fn version_of(docs List[Open], path String) Int {
	for doc in docs {
		if doc.path == path { return doc.version }
	}
	return -1
}

// The nearest ancestor of `dir` holding `ms.toml`, or `dir`.
export fn project_root(dir String) String {
	manifest := find_enclosing_manifest(dir)
	if manifest == null { return dir.clone() }

	return dirname(manifest)
}

// Whether any part of the relative path is hidden or a dependency folder.
fn skipped(relative String) Bool {
	for part in relative.split("/") {
		if part.starts_with(".") or part == "node_modules" or part == "vendor" {
			return true
		}
	}
	return false
}

// The `.ms` files below `root`, sorted.
fn files_below(root String) List[String] {
	found := glob(root, GlobOptions(patterns: ["**/*.ms"]))
	if found.is_error() { return [] }

	var out = List[String]()

	for entry in found.get() {
		if entry.entry.directory or skipped(entry.path) { continue }

		out.append(join([root.clone(), entry.path.clone()]))
	}

	out.sort()
	return out
}

// The files of every project the open documents and the roots belong to, sorted, each
// once.
export fn workspace_files(docs List[Open], roots List[String]) List[String] {
	var unique = Set[String]()
	var out = List[String]()
	var projects = docs.map(d => project_root(dirname(d.path)))
	projects.extend(roots.map(r => project_root(r)))

	for project in projects {
		if unique.contains(project) { continue }

		unique.add(project.clone())

		for path in files_below(project) {
			if unique.contains(path) { continue }

			unique.add(path.clone())
			out.append(path.clone())
		}
	}

	out.sort()
	return out
}

type Symbol {
	name, uri String
	kind, line, character, end Int
}

fn mentions(
	text,
	needle String,
) Bool => (needle.is_empty() or text.lower().contains(needle.lower()))

fn kind_of(tag UInt8) Int {
	if tag == NK_TYPE_DECL or tag == NK_TYPE_ALIAS or tag == NK_EXTERN_TYPE { return 5 }
	if tag == NK_ENUM_DECL { return 10 }
	if tag == NK_INTERFACE_DECL { return 11 }
	if tag == NK_CONST_DECL { return 14 }

	return 12
}

fn compare_symbol(a, b Symbol) Int {
	if a.kind != b.kind { return a.kind - b.kind }
	if a.uri != b.uri { return if a.uri < b.uri { -1 } else { 1 } }
	if a.line != b.line { return a.line - b.line }
	if a.character != b.character { return a.character - b.character }
	if a.name != b.name { return if a.name < b.name { -1 } else { 1 } }

	return 0
}

fn symbol_json(item Symbol) String {
	return (
		"{\"name\":"
		+ json_quote(item.name)
		+ f",\"kind\":{item.kind},\"location\":"
		+ "{\"uri\":"
		+ json_quote(item.uri)
		+ ",\"range\":{\"start\":{\"line\":"
		+ f"{item.line},\"character\":{item.character}"
		+ "},\"end\":{\"line\":"
		+ f"{item.line},\"character\":{item.end}"
		+ "}}}}"
	)
}

// The `workspace/symbol` result.
export fn workspace_symbols(docs List[Open], roots List[String], query String) String {
	var found = List[Symbol]()

	for path in workspace_files(docs, roots) {
		var text = ""
		var uri = path_to_uri(path)
		var open = false

		for doc in docs {
			if doc.path != path { continue }

			text = doc.text.clone()
			uri = doc.uri.clone()
			open = true
		}

		if not open {
			raw := read_file(path).wait()
			if raw.is_error() { continue }

			read := raw.get().into_string()
			if read == null { continue }

			text = read.clone()
		}

		if not mentions(text, query) { continue }

		ast := parse(0, text)
		starts := line_starts(text)

		for decl in ast.decls {
			if ast.lhs(decl) == 0 { continue }

			tag := ast.tag(decl)
			name := ast.strings.get(ast.lhs(decl)).clone()
			if not mentions(name, query) { continue }

			at := find_name(text, ast.span(decl).start.to_int(), name)
			if at < 0 { continue }

			place := position_at(text, starts, at)
			end := position_at(text, starts, at + name.length())
			found.append(
				Symbol(
					name: name,
					uri: uri.clone(),
					kind: if tag == NK_FN_DECL and not receiver_of(
						ast,
						decl,
					).is_empty() { 6 } else { kind_of(tag) },
					line: place.line,
					character: place.character,
					end: end.character,
				)
			)
		}
	}

	found.sort(compare_symbol)
	return "[" + found.map(s => symbol_json(s)).join(",") + "]"
}
