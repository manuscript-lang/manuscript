// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Hover on a literal or an operator: the text and the type of the expression it makes.
import (
	type_over from "./members.ms",
	hover_result from "./protocol.ms",
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	Ast, NK_BINARY from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	TK_FALSE,
	TK_FLOAT,
	TK_FSTRING,
	TK_INT,
	TK_NOT,
	TK_NULL,
	TK_SELF,
	TK_STRING,
	TK_TRUE from "@syntax/token.ms",
)

fn is_literal(kind UInt8) Bool {
	return (
		kind == TK_INT
		or kind == TK_FLOAT
		or kind == TK_STRING
		or kind == TK_FSTRING
		or kind == TK_TRUE
		or kind == TK_FALSE
		or kind == TK_NULL
	)
}

fn result(source String, start, end Int, shown, ty String) String {
	return hover_result(source, start, end, f"```manuscript\n{shown} {ty}\n```")
}

// The type of the smallest checked expression that spans the operator at `a..b` and
// the operands around it.
export fn enclosing_type(hir HirModule, file UInt32, a, b Int) UInt32? {
	var best UInt32? = null
	var width = 0

	for id in 1..hir.tags.length() {
		span := hir.spans[id]
		if span.file != file or span.start.to_int() > a or span.end.to_int() < b { continue }

		size := span.end.to_int() - span.start.to_int()
		if size <= b - a { continue }

		if best == null or size < width {
			best = hir.tys[id]
			width = size
		}
	}

	return best
}

// The type of `self` in the method around bytes `a..b`: its first parameter.
fn receiver_type_at(hir HirModule, file UInt32, a, b Int) UInt32? {
	var best UInt32? = null
	var width = 0

	for func in hir.funcs {
		span := func.span
		if span.file != file or span.start.to_int() > a or span.end.to_int() < b { continue }
		if func.param_names.is_empty() or func.param_names[0] != "self" { continue }

		size := span.end.to_int() - span.start.to_int()

		if best == null or size < width {
			best = func.param_types[0]
			width = size
		}
	}

	return best
}

// The hover of the literal, `self`, `not` or binary operator at `offset`, or `null`.
export fn expression_hover(
	hir HirModule,
	file UInt32,
	ast Ast,
	source String,
	offset Int,
) String? {
	tokens := lex(0, source).tokens

	for i in 0..tokens.kinds.length() {
		a := tokens.starts[i].to_int()
		b := tokens.ends[i].to_int()
		if offset < a or offset > b or not is_literal(tokens.kinds[i]) { continue }

		ty := type_over(hir, file, a.to_uint32() or 0, b.to_uint32() or 0)
		if ty == null { return null }

		return result(source, a, b, source.slice(a, b), type_show(hir, ty))
	}

	for i in 0..tokens.kinds.length() {
		a := tokens.starts[i].to_int()
		b := tokens.ends[i].to_int()
		if offset < a or offset > b { continue }

		if tokens.kinds[i] == TK_SELF {
			ty := receiver_type_at(hir, file, a, b)
			if ty == null { return null }

			return result(source, a, b, "self", type_show(hir, ty))
		}

		if tokens.kinds[i] == TK_NOT {
			ty := enclosing_type(hir, file, a, a)
			if ty == null { return null }

			return result(source, a, b, "not", type_show(hir, ty))
		}
	}

	for id in 1..ast.tags.length() {
		node := id.to_uint32() or 0
		if ast.tag(node) != NK_BINARY { continue }

		span := ast.span(node)

		// The node is the operator; the checked expression spans both operands.
		a := span.start.to_int()
		b := span.end.to_int()
		if offset < a or offset > b { continue }

		ty := enclosing_type(hir, file, a, b)
		if ty == null { return null }

		return result(source, a, b, source.slice(a, b), type_show(hir, ty))
	}

	return null
}
