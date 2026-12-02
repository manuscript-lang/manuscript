// Go to definition, references, document highlights and prepare-rename over the name
// occurrences of one document (`@tooling/occurrences.ms`).
import (
	json_quote from "./rpc.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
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
		// has none, and a call is not tied to the method it calls.
		if (
			item.def_start < 0
			or item.kind == OCC_METHOD
			or item.kind == OCC_FIELD
			or item.kind == OCC_CASE
		) { continue }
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
