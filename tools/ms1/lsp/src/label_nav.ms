// ms: allow_effect std.system.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// A label written in a call: `scale: 2` names a parameter of the function, `x: 1` a
// field of the record, `radius: 3` a field of the enum case.
import (
	is_word from "./completion_item.ms",
	operation_text from "./declaration_text.ms",
	member_declaration_text, param_type_text from "./hover.ms",
	site_array, spec_path from "./navigation.ms",
	hover_result from "./protocol.ms",
	StdIndex from "./std_index.ms",
	Position, offset_at from "./text.ms",
	Open, text_of_file, uri_of_file from "./workspace.ms",
	Ast,
	NK_CALL,
	NK_CALL_EXPR,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_IDENT,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_TYPE_APPLY,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	OCC_CASE,
	OCC_FIELD,
	OCC_PARAM,
	find_name,
	import_names,
	occurrences from "@tooling/occurrences.ms",
)

// Where the parameter or field a label names is declared.
export type LabelSite {
	path, text String
	start Int
	is_param Bool
}

// The label written at `offset`, and the call it belongs to: its name, and the case
// written in front of it for `Enum.Case(...)`.
type LabelUse {
	name, callee, case_name String
}

fn callee_of(ast &Ast, call UInt32) LabelUse? {
	if ast.tag(call) == NK_CALL {
		return LabelUse(
			name: "", callee: ast.strings.get(ast.lhs(call)).clone(), case_name: ""
		)
	}

	var target = ast.lhs(call)
	if ast.tag(target) == NK_TYPE_APPLY { target = ast.lhs(target) }
	if ast.tag(target) == NK_IDENT {
		return LabelUse(
			name: "", callee: ast.strings.get(ast.lhs(target)).clone(), case_name: ""
		)
	}
	if ast.tag(target) != NK_MEMBER { return null }

	owner := ast.lhs(target)
	if ast.tag(owner) != NK_IDENT { return null }

	return LabelUse(
		name: "", callee: ast.strings.get(ast.lhs(owner)).clone(),
		case_name: ast.strings.get(ast.rhs(target)).clone()
	)
}

// The label under `offset` of a call and where its call goes.
fn label_use(ast &Ast, source &String, offset Int) LabelUse? {
	for id in 1..ast.tags.length().to_int_wrapping() {
		call := id.to_uint32() or 0
		tag := ast.tag(call)
		if tag != NK_CALL and tag != NK_CALL_EXPR { continue }

		ex := ast.rhs(call).to_int()

		for k in 0..ast.extra[ex].to_int() {
			arg := ast.extra[ex + 1 + k]
			if ast.tag(arg) != NK_NAMED_ARG { continue }

			name := ast.strings.get(ast.lhs(arg)).clone()
			at := find_name(source, ast.span(arg).start.to_int(), name)
			if at < 0 or offset < at or offset > at + name.length().to_int_wrapping() {
				continue
			}

			found := callee_of(ast, call)
			if found == null { return null }

			return LabelUse(
				name: name, callee: found.callee.clone(),
				case_name: found.case_name.clone()
			)
		}
	}

	return null
}

// The site in `text` of the member `use.name` of the declaration named `use.callee`.
fn site_in(path, text &String, use &LabelUse) LabelSite? {
	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) == NK_IMPORT_DECL or ast.lhs(decl) == 0 { continue }
		if ast.strings.get(ast.lhs(decl)) != use.callee { continue }

		tag := ast.tag(decl)
		span := ast.span(decl)
		wanted := if tag == NK_FN_DECL { OCC_PARAM } else { OCC_FIELD }
		var inside = tag != NK_ENUM_DECL or use.case_name.is_empty()

		for item in occurrences(ast, text) {
			if item.start < span.start.to_int() or item.start >= span.end.to_int() {
				continue
			}

			if tag == NK_ENUM_DECL and item.kind == OCC_CASE {
				inside = item.name == use.case_name
			}

			is_label := item.kind == wanted and item.name == use.name
			if inside and is_label and item.start == item.def_start {
				return LabelSite(
					path: path.clone(), text: text.clone(), start: item.start,
					is_param: tag == NK_FN_DECL
				)
			}
		}

		if tag == NK_TYPE_DECL or tag == NK_FN_DECL or tag == NK_ENUM_DECL {
			return null
		}
	}

	return null
}

// The parameter or field the label written at `offset` of the document names.
export fn label_site(
	docs &List[Open], std &StdIndex, path, source &String, offset Int
) LabelSite? {
	ast := parse(0, source)
	use := label_use(ast, source, offset)
	if use == null { return null }

	local := site_in(path, source, use)
	if local != null { return local }

	for item in import_names(ast, source) {
		if item.local != use.callee { continue }

		module := spec_path(path, item.spec)
		if module == null { return null }

		text := text_of_file(docs, module)
		if text == null { return null }

		return site_in(
			module,
			text,
			LabelUse(
				name: use.name.clone(), callee: item.orig.clone(),
				case_name: use.case_name.clone()
			),
		)
	}

	return prelude_site(std, use)
}

// The label of a call of a type or function every program loads (`Error(kind: ...)`).
fn prelude_site(std &StdIndex, use &LabelUse) LabelSite? {
	found := std.methods.get(f"type {use.callee}")
	function := std.methods.get(f"fn {use.callee}")
	var file String? = null

	if found != null {
		file = found.path.clone()
	} else if function != null {
		file = function.path.clone()
	}

	if file == null { return null }

	text := text_of_file([], file or "")
	if text == null { return null }

	return site_in(file or "", text, use)
}

// The `textDocument/definition` result for a label written at `position`, or `null`.
export fn label_definition(
	docs &List[Open], std &StdIndex, path, source &String, position &Position
) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	site := label_site(docs, std, path, source, offset)
	if site == null { return null }

	use := label_use(parse(0, source), source, offset)
	if use == null { return null }

	return site_array(
		uri_of_file(docs, site.path), site.text, site.start,
		site.start + use.name.length().to_int_wrapping()
	)
}

// The hover text of the parameter or field `name` declared at `site`.
fn label_text(site &LabelSite, name &String) String? {
	declared := parse(0, site.text)
	if not site.is_param {
		return member_declaration_text(site.text, declared, site.start, name, false)
	}

	shown := param_type_text(declared, site.text, site.start, name)
	if shown == null { return null }

	return f"```manuscript\n{name} {shown}\n```"
}

// The `textDocument/hover` result for a label written at `position`, or `null`.
export fn label_hover(
	docs &List[Open], std &StdIndex, path, source &String, position &Position
) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	site := label_site(docs, std, path, source, offset)
	use := label_use(parse(0, source), source, offset)
	if site == null or use == null { return null }

	text := label_text(site, use.name)
	if text == null { return null }

	at := find_name(source, offset - use.name.length().to_int_wrapping() - 1, use.name)
	return hover_result(source, at, at + use.name.length().to_int_wrapping(), text)
}

// A case of an enum of this document written without its enum, as in a `match` pattern.
type CaseUse {
	name, owner String
	at, start, end Int
}

fn case_use(ast &Ast, source &String, offset Int) CaseUse? {
	bytes := source.view_bytes()
	var start = offset
	while start > 0 and is_word(bytes.get((start - 1).to_uint64_wrapping())) {
		start -= 1
	}

	var end = offset
	while (
		end < bytes.length().to_int_wrapping()
		and is_word(bytes.get(end.to_uint64_wrapping()))
	) {
		end += 1
	}
	if start == end or (start > 0 and bytes.get((start - 1).to_uint64_wrapping()) == 46) {
		return null
	}

	name := source.slice(start.to_uint64_wrapping(), end.to_uint64_wrapping())

	for decl in ast.decls {
		if ast.tag(decl) != NK_ENUM_DECL { continue }

		span := ast.span(decl)

		for item in occurrences(ast, source) {
			inside := (
				item.start >= span.start.to_int() and item.start < span.end.to_int()
			)
			if inside and item.kind == OCC_CASE and item.name == name {
				return CaseUse(
					name: name.clone(), owner: ast.strings.get(ast.lhs(decl)).clone(),
					at: item.def_start, start: start, end: end
				)
			}
		}
	}

	return null
}

// The `textDocument/definition` result for a case written in a pattern.
export fn case_definition(uri, source &String, position &Position) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	use := case_use(parse(0, source), source, offset)
	if use == null { return null }

	return site_array(uri, source, use.at, use.at + use.name.length().to_int_wrapping())
}

// The `textDocument/hover` result for a case written in a pattern.
export fn case_hover(source &String, position &Position) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	use := case_use(parse(0, source), source, offset)
	if use == null { return null }

	return hover_result(
		source, use.start, use.end, f"```manuscript\n{use.name} {use.owner}\n```"
	)
}

// The `textDocument/hover` result for the name of a function an interface lists: the
// line as written, with the comment above it.
export fn interface_member_hover(source &String, position &Position) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	ast := parse(0, source)

	for decl in ast.decls {
		if ast.tag(decl) != NK_INTERFACE_DECL { continue }

		ex := ast.rhs(decl).to_int()

		for k in 0..ast.extra[ex + 1].to_int() {
			member := ast.extra[ex + 2 + k]
			name := ast.strings.get(ast.lhs(member)).clone()
			at := find_name(source, ast.span(member).start.to_int(), name)
			if at < 0 or offset < at or offset > at + name.length().to_int_wrapping() {
				continue
			}

			return hover_result(
				source, at, at + name.length().to_int_wrapping(),
				operation_text(source, at, "")
			)
		}
	}

	return null
}
