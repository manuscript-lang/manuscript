// The items of `textDocument/completion` and how they are written.
import (
	CompletionItem, Markup, TextEdit from "./protocol.ms",
	Range from "./text.ms",
	read_fn_param_default from "@hir/check_helpers.ms",
	Ast from "@syntax/ast.ms",
)

export type Item {
	label, detail, documentation, sort, insert String
	kind, format Int
	// Edits elsewhere in the document when the item is accepted.
	additional List[TextEdit] = []
}

export fn is_word(b UInt8) Bool {
	return (
		b == 95 or (b >= 48 and b <= 57) or (b >= 97 and b <= 122)
		or (b >= 65 and b <= 90) or b >= 128
	)
}

fn lower(b UInt8) UInt8 => if b >= 65 and b <= 90 { b + 32 } else { b }

// Whether the letters of `query` appear in `name` in order, ignoring case.
export fn name_matches(name, query &String) Bool {
	q := query.view_bytes()
	var at = 0
	for b in name.to_bytes().values() {
		if at < q.length().to_int_wrapping() and lower(b) == lower(q[at]) { at += 1 }
	}
	return at == q.length().to_int_wrapping()
}

export fn call_text(
	name &String, variables, labels &List[String], skip &List[Bool]
) String {
	var out = name.clone()

	if not variables.is_empty() {
		out += "["

		for i in 0..variables.length().to_int_wrapping() {
			if i > 0 { out += ", " }
			out += "${" + f"{i + 1}:" + variables[i] + "}"
		}

		out += "]"
	}

	out += "("

	var at = variables.length() + 1
	var written = 0

	for i in 0..labels.length().to_int_wrapping() {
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
export fn function_snippet(ast &Ast, decl UInt32, name &String) String {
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

// By sort text, then detail.
export fn item_order(a, b &Item) Int {
	if a.sort != b.sort { return if a.sort < b.sort { -1 } else { 1 } }
	if a.detail != b.detail { return if a.detail < b.detail { -1 } else { 1 } }

	return 0
}

// `item` as the protocol's completion item, replacing `range` with its text.
export fn completion_item(item &Item, range &Range) CompletionItem => CompletionItem(
	item.label.clone(),
	item.kind,
	item.sort.clone(),
	item.label.clone(),
	item.format,
	TextEdit(range.clone(), item.insert.clone()),
	if item.detail.is_empty() { null } else { item.detail.clone() },
	if item.additional.is_empty() { null } else { item.additional.clone() },
	if item.documentation.is_empty() {
		null
	} else {
		Markup("markdown", item.documentation.clone())
	}
)
