// The items of `textDocument/completion` and how they are written.
import (
	json_quote from "./rpc.ms",
	line_starts, position_at from "./text.ms",
	read_fn_param_default from "@hir/check_helpers.ms",
	Ast from "@syntax/ast.ms",
)

export type Item {
	label, detail, documentation, sort, insert String
	kind, format Int
	// Edits elsewhere in the document, as JSON, when the item is accepted.
	additional String = ""
}

export fn is_word(b UInt8) Bool {
	return (
		b == 95
		or (b >= 48 and b <= 57)
		or (b >= 97 and b <= 122)
		or (b >= 65 and b <= 90)
		or b >= 128
	)
}

fn lower(b UInt8) UInt8 => if b >= 65 and b <= 90 { b + 32 } else { b }

// Whether the letters of `query` appear in `name` in order, ignoring case.
export fn name_matches(name, query String) Bool {
	q := query.to_bytes()
	var at = 0
	for b in name.to_bytes().values() {
		if at < q.length() and lower(b) == lower(q[at]) { at += 1 }
	}
	return at == q.length()
}

export fn call_text(
	name String,
	variables,
	labels List[String],
	skip List[Bool],
) String {
	var out = name.clone()

	if not variables.is_empty() {
		out += "["

		for i in 0..variables.length() {
			if i > 0 { out += ", " }
			out += "${" + f"{i + 1}:" + variables[i] + "}"
		}

		out += "]"
	}

	out += "("

	var at = variables.length() + 1
	var written = 0

	for i in 0..labels.length() {
		if skip[i] { continue }

		if written > 0 { out += ", " }
		if labels.length() != 1 and not labels[i].is_empty() {
			out += labels[i] + ": "
		}
		out += "${" + f"{at}:" + labels[i] + "}"
		at += 1
		written += 1
	}

	return out + ")$0"
}

// The text a call of function `decl` inserts, with a placeholder for each parameter
// that has no default.
export fn function_snippet(ast Ast, decl UInt32, name String) String {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 2].to_int()
	var labels = List[String]()
	var skip = List[Bool]()

	for i in 0..count {
		labels.append(ast.strings.get(ast.extra[ex + 3 + i * 2]).clone())
		skip.append(read_fn_param_default(ast, ex, count, i) != 0)
	}

	return call_text(name, ast.type_params(decl), labels, skip)
}

export fn range_json(source String, a, b Int) String {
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

// By sort text, then detail.
export fn item_order(a, b Item) Int {
	if a.sort != b.sort { return if a.sort < b.sort { -1 } else { 1 } }
	if a.detail != b.detail { return if a.detail < b.detail { -1 } else { 1 } }

	return 0
}

export fn item_json(item Item, range String) String {
	var out = (
		"{\"label\":"
		+ json_quote(item.label)
		+ f",\"kind\":{item.kind},\"sortText\":"
		+ json_quote(item.sort)
		+ ",\"filterText\":"
		+ json_quote(item.label)
		+ f",\"insertTextFormat\":{item.format},\"textEdit\":"
		+ "{\"range\":"
		+ range
		+ ",\"newText\":"
		+ json_quote(item.insert)
		+ "}"
	)
	if not item.detail.is_empty() { out += ",\"detail\":" + json_quote(item.detail) }
	if not item.additional.is_empty() {
		out += ",\"additionalTextEdits\":[" + item.additional + "]"
	}
	if not item.documentation.is_empty() {
		out += (
			",\"documentation\":{\"kind\":\"markdown\",\"value\":"
			+ json_quote(item.documentation)
			+ "}"
		)
	}
	return out + "}"
}
