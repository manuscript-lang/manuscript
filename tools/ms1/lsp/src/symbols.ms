// The outline: one symbol per top-level declaration, with the fields, cases and methods
// of a type, enum, interface or method as children. Port of `lsp_document_symbols` in
// src/lsp/lsp_symbols.c.
import (
	JsonValue from "@std/data/json.ms",

	DocumentSymbol, Member, Method, encode, raw from "./protocol.ms",
	Range, line_starts, range_between from "./text.ms",
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_INT_LIT,
	NK_STR_LIT,
	NK_TEST_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

KIND_FUNCTION Int := 12
KIND_CONSTANT Int := 14
KIND_CLASS Int := 5
KIND_ENUM Int := 10
KIND_INTERFACE Int := 11
KIND_METHOD Int := 6
KIND_FIELD Int := 8
KIND_ENUM_MEMBER Int := 22

type Outline {
	source String
	starts List[Int]
}

fn is_word(b UInt8) Bool {
	return (
		(b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
		or b == 95
	)
}

// The offset of the first whole-word `name` on the line holding `from`, at or after
// `from`.
fn Outline.name_at(from Int, name &String) Int? {
	bytes := self.source.view_bytes()
	want := name.view_bytes()
	if want.length() == 0 { return null }

	var i = from

	while (
		i + want.length().to_int_wrapping() <= bytes.length().to_int_wrapping()
		and bytes.get(i.to_uint64_wrapping()) != 10
	) {
		var same = true

		for k in 0..want.length().to_int_wrapping() {
			if (
				bytes.get((i + k).to_uint64_wrapping()) != want.get(
					k.to_uint64_wrapping()
				)
			) {
				same = false
				break
			}
		}

		before_ok := i == 0 or not is_word(bytes.get((i - 1).to_uint64_wrapping()))
		after := i + want.length().to_int_wrapping()
		after_ok := (
			after >= bytes.length().to_int_wrapping()
			or not is_word(bytes.get(after.to_uint64_wrapping()))
		)
		if same and before_ok and after_ok { return i }

		i += 1
	}

	return null
}

fn Outline.range(start, end Int) Range => range_between(
	self.source, self.starts, start, end
)

// The range of `name` on the line of `offset`, else an empty range at the offset.
fn Outline.selection(offset Int, name &String) Range {
	at := self.name_at(offset, name)
	if at == null { return self.range(offset, offset) }

	return self.range(at, at + name.view_bytes().length().to_int_wrapping())
}

// The end of the block that precedes `next`, without trailing blank space.
fn Outline.block_end(next Int) Int {
	bytes := self.source.view_bytes()
	var at = if next > bytes.length().to_int_wrapping() { bytes.length() } else { next.to_uint64_wrapping() }
	if at < bytes.length() {
		while at > 0 and bytes.get(at - 1) != 10 { at -= 1 }
	}

	while at > 0 {
		b := bytes.get(at - 1)
		if b != 32 and b != 9 and b != 13 and b != 10 { break }

		at -= 1
	}

	return at.to_int_wrapping()
}

fn Outline.line_end(offset Int) Int {
	bytes := self.source.view_bytes()
	var at = offset
	while (
		at < bytes.length().to_int_wrapping()
		and bytes.get(at.to_uint64_wrapping()) != 10
	) {
		at += 1
	}
	if at > offset and bytes.get((at - 1).to_uint64_wrapping()) == 13 { at -= 1 }
	return at
}

// The parameters and result of the function declared at `offset`, as written after its
// name.
fn Outline.fn_detail(offset Int, name &String) String {
	at := self.name_at(offset, name)
	if at == null { return "" }

	bytes := self.source.view_bytes()
	var i = at + name.view_bytes().length().to_int_wrapping()
	var depth = 0
	var start = i

	while (
		i < bytes.length().to_int_wrapping() and bytes.get(i.to_uint64_wrapping()) != 10
	) {
		b := bytes.get(i.to_uint64_wrapping())
		if b == 40 or b == 91 { depth += 1 }
		if b == 41 or b == 93 { depth -= 1 }
		if (
			depth == 0
			and (
				b == 123
				or (
					b == 61 and i + 1 < bytes.length().to_int_wrapping()
					and bytes.get((i + 1).to_uint64_wrapping()) == 62
				)
			)
		) {
			break
		}

		i += 1
	}

	if start >= i { return "" }

	return self.source.slice(
		start.to_uint64_wrapping(), i.to_uint64_wrapping()
	).trim().clone()
}

// The type of a constant written as a literal; others have none until the checker names
// it.
fn const_detail(ast &Ast, decl UInt32) String {
	ex := ast.rhs(decl).to_int()
	init := ast.extra[ex + 2]
	if init == 0 { return "" }

	tag := ast.tag(init)
	if tag == NK_INT_LIT { return "Int" }
	if tag == NK_STR_LIT { return "String" }

	return ""
}

fn symbol(
	name, detail &String, kind Int, range, selection &Range, children &List[JsonValue]
) DocumentSymbol => DocumentSymbol(
	name.clone(), detail.clone(), kind, range.clone(), selection.clone(),
	if children.is_empty() { null } else { children.clone() }
)

// A member of the symbol above it, without detail text.
fn child(name &String, kind Int, range, selection &Range) JsonValue => raw(
	encode(Member(name.clone(), kind, range.clone(), selection.clone()))
)

fn method_child(o &Outline, name &String, from, end Int) JsonValue {
	at := o.name_at(from, name) or from
	stop := if end > at { end } else { at }
	return raw(encode(Method(
		name.clone(), "", KIND_METHOD, o.range(at, stop), o.selection(from, name)
	)))
}

fn receiver_of(ast &Ast, decl UInt32) String {
	ex := ast.rhs(decl).to_int()
	pc := ast.extra[ex + 2].to_int()
	at := ex + 3 + pc * 2 + 1
	if at >= ast.extra.length().to_int_wrapping() { return "" }

	id := ast.extra[at]
	return if id == 0 { "" } else { ast.strings.get(id).clone() }
}

fn declaration(o &Outline, ast &Ast, decl UInt32, end Int) DocumentSymbol {
	tag := ast.tag(decl)
	start := ast.span(decl).start.to_int()
	name := ast.strings.get(ast.lhs(decl)).clone()
	ex := ast.rhs(decl).to_int()
	whole := o.range(start, end)

	if tag == NK_FN_DECL {
		recv := receiver_of(ast, decl)
		if not recv.is_empty() {
			return symbol(
				recv, "", KIND_CLASS, whole, o.range(start, start),
				[method_child(o, name, start, end)]
			)
		}

		return symbol(
			name, o.fn_detail(start, name), KIND_FUNCTION, whole,
			o.selection(start, name), []
		)
	}

	if tag == NK_CONST_DECL {
		return symbol(
			name, const_detail(ast, decl), KIND_CONSTANT, whole,
			o.selection(start, name), []
		)
	}

	if tag == NK_TYPE_DECL {
		var fields = List[JsonValue]()
		var from = start
		count := ast.extra[ex + 1].to_int()

		for i in 0..count {
			field := ast.strings.get(ast.extra[ex + 2 + i * 3]).clone()
			at := o.find_after(from, field)
			if at == null { continue }

			fields.append(child(
				field, KIND_FIELD, o.range(at, o.line_end(at)),
				o.range(at, at + field.view_bytes().length().to_int_wrapping())
			))
			from = at + field.view_bytes().length().to_int_wrapping()
		}

		return symbol(name, "", KIND_CLASS, whole, o.selection(start, name), fields)
	}

	if tag == NK_ENUM_DECL {
		var cases = List[JsonValue]()
		var from = start
		count := ast.extra[ex + 1].to_int()
		var cursor = ex + 2

		for _i in 0..count {
			case_name := ast.strings.get(ast.extra[cursor]).clone()
			cursor += 2 + ast.extra[cursor + 1].to_int() * 2

			at := o.find_after(from + 1, case_name)
			if at == null { continue }

			span := o.range(at, at + case_name.view_bytes().length().to_int_wrapping())
			cases.append(child(case_name, KIND_ENUM_MEMBER, span, span))
			from = at + case_name.view_bytes().length().to_int_wrapping()
		}

		return symbol(name, "", KIND_ENUM, whole, o.selection(start, name), cases)
	}

	if tag == NK_INTERFACE_DECL {
		var methods = List[JsonValue]()
		count := ast.extra[ex + 1].to_int()

		for i in 0..count {
			m := ast.extra[ex + 2 + i]
			m_name := ast.strings.get(ast.lhs(m)).clone()
			m_start := ast.span(m).start.to_int()
			m_end := if i + 1 < count {
				o.block_end(ast.span(ast.extra[ex + 3 + i]).start.to_int())
			} else {
				end
			}
			methods.append(method_child(o, m_name, m_start, m_end))
		}

		return symbol(
			name, "", KIND_INTERFACE, whole, o.selection(start, name), methods
		)
	}

	if tag == NK_TYPE_ALIAS {
		return symbol(name, "", KIND_CLASS, whole, o.selection(start, name), [])
	}

	return symbol(name, "", KIND_FUNCTION, whole, o.selection(start, name), [])
}

// The first whole-word `name` at or after `from`, across lines.
fn Outline.find_after(from Int, name &String) Int? {
	bytes := self.source.view_bytes()
	var line = from

	while line < bytes.length().to_int_wrapping() {
		at := self.name_at(line, name)
		if at != null { return at }

		var i = line
		while (
			i < bytes.length().to_int_wrapping()
			and bytes.get(i.to_uint64_wrapping()) != 10
		) {
			i += 1
		}
		line = i + 1
	}

	return null
}

// The outline of `source` as the elements of a JSON array.
export fn document_symbols(source &String) String {
	ast := parse(0, source)
	o := Outline(source: source.clone(), starts: line_starts(source))
	var out = List[DocumentSymbol]()

	for i in 0..ast.decls.length().to_int_wrapping() {
		decl := ast.decls[i]
		tag := ast.tag(decl)

		if tag == NK_TEST_DECL {
			name := ast.strings.get(ast.lhs(decl)).trim_chars("\"").clone()
			start := ast.span(decl).start.to_int()
			next := if i + 1 < ast.decls.length().to_int_wrapping() {
				ast.span(ast.decls[i + 1]).start.to_int()
			} else {
				source.view_bytes().length().to_int_wrapping()
			}
			end := o.block_end(next)
			stop := if end < start { start } else { end }
			out.append(symbol(
				"test " + name, "", KIND_FUNCTION, o.range(start, stop),
				o.range(start, start), []
			))
			continue
		}

		if tag == 2 { continue }

		start := ast.span(decl).start.to_int()
		next := if i + 1 < ast.decls.length().to_int_wrapping() {
			ast.span(ast.decls[i + 1]).start.to_int()
		} else {
			source.view_bytes().length().to_int_wrapping()
		}
		end := o.block_end(next)
		out.append(declaration(o, ast, decl, if end < start { start } else { end }))
	}

	return encode(out)
}
