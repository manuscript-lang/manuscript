// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/inlayHint` and `textDocument/typeDefinition`: the type of a binding the
// checker inferred, shown after its name, and the declaration of a binding's type.
import (
	binding_type, checked from "./hover.ms",
	receiver_name from "./members.ms",
	json_quote from "./rpc.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	NK_ENUM_DECL, NK_INTERFACE_DECL, NK_TYPE_ALIAS, NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	OCC_LOCAL, Occurrence, find_name, occurrences from "@tooling/occurrences.ms",
)

type Hint {
	line, character Int
	label String
}

// Whether the text after a binding's name starts a plain binding (`:=` or `=`), which
// has no written type.
fn binds_inferred(source String, end Int) Bool {
	bytes := source.view_bytes()
	var at = end
	while at < bytes.length() and (bytes.get(at) == 32 or bytes.get(at) == 9) { at += 1 }
	if at >= bytes.length() { return false }

	next := if at + 1 < bytes.length() {
		bytes.get(at + 1)
	} else {
		0
	}
	if bytes.get(
		at
	) == 58 { return next == 61 }

	return bytes.get(at) == 61 and next != 61
}

fn after(line, character Int, than Position) Bool {
	return line > than.line or (line == than.line and character >= than.character)
}

fn hint_json(item Hint) String {
	return (
		"{\"position\":{\"line\":"
		+ f"{item.line},\"character\":{item.character}"
		+ "},\"label\":"
		+ json_quote(item.label)
		+ ",\"kind\":1,\"paddingLeft\":false,\"paddingRight\":false}"
	)
}

// The `textDocument/inlayHint` result for the bindings inside `from..to`.
export fn inlay_hints(
	path,
	source String,
	overlay Map[String, String],
	from,
	to Position,
) String {
	ast := parse(0, source)
	done := checked(path, overlay)
	if done == null { return "[]" }

	starts := line_starts(source)
	var hints = List[Hint]()

	for hit in occurrences(ast, source) {
		if hit.kind != OCC_LOCAL or hit.start != hit.def_start { continue }
		if not binds_inferred(source, hit.end) { continue }

		shown := binding_type(done, ast, source, hit)
		if shown == null or shown.contains("<error>") { continue }

		at := position_at(source, starts, hit.end)
		if (
			not after(at.line, at.character, from)
			or not after(to.line, to.character, at)
		) {
			continue
		}

		hints.append(Hint(line: at.line, character: at.character, label: f" {shown}"))
	}

	hints.sort(
		(
			a,
			b,
		) => if a.line != b.line { a.line - b.line } else { a.character - b.character }
	)
	return "[" + hints.map(h => hint_json(h)).join(",") + "]"
}

fn range_json(source String, a, b Int) String {
	starts := line_starts(source)
	from := position_at(source, starts, a)
	to := position_at(source, starts, b)
	return (
		"{\"start\":{\"line\":"
		+ f"{from.line},\"character\":{from.character}"
		+ "},\"end\":{\"line\":"
		+ f"{to.line},\"character\":{to.character}"
		+ "}}"
	)
}

// The `textDocument/typeDefinition` result: where the type of the binding under the
// cursor is declared in this file.
export fn type_definition(
	uri,
	path,
	source String,
	overlay Map[String, String],
	position Position,
) String {
	offset := offset_at(source, position, true) or 0
	ast := parse(0, source)
	var hit Occurrence? = null
	for item in occurrences(ast, source) {
		if item.start <= offset and offset <= item.end { hit = item.clone() }
	}

	found := hit.clone()
	if found == null { return "null" }

	done := checked(path, overlay)
	if done == null { return "null" }

	shown := binding_type(done, ast, source, found)
	if shown == null { return "null" }

	name := receiver_name(shown)

	for decl in ast.decls {
		tag := ast.tag(decl)
		is_type := (
			tag == NK_TYPE_DECL
			or tag == NK_ENUM_DECL
			or tag == NK_INTERFACE_DECL
			or tag == NK_TYPE_ALIAS
		)
		if not is_type or ast.strings.get(
			ast.lhs(decl)
		) != name { continue }

		at := find_name(source, ast.span(decl).start.to_int(), name)
		if at < 0 { continue }

		return (
			"[{\"uri\":"
			+ json_quote(uri)
			+ ",\"range\":"
			+ range_json(source, at, at + name.length())
			+ "}]"
		)
	}

	return "null"
}
