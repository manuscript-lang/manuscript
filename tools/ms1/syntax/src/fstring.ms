// The interpolations of an f-text literal, which the checker and `ms fmt --drop-labels`
// both read.
import (
	Bytes from "@std/bytes.ms",

	Ast, dedent_multiline from "./ast.ms",
	parse_expr_source from "./parser.ms",
	Span from "./span.ms",
)

// One `{expression}` of an f-text literal's body: the offsets of its `{` and `}`.
export type FstrExpr {
	open, close Int
}

// The body of the f-text token `token`: what lies between its quotes, dedented for a
// multi-line one.
export fn fstr_body(token &String) String {
	if (
		token.starts_with("f\"\"\"") and token.ends_with("\"\"\"")
		and token.length() >= 7
	) {
		return dedent_multiline(token.slice(4, token.length() - 3))
	}
	if token.starts_with("f\"") and token.ends_with("\"") and token.length() >= 3 {
		return token.slice(2, token.length() - 1)
	}

	return token.clone()
}

// The interpolations of `body`, in order. `\u{..}` is one escape: its braces start no
// interpolation.
export fn fstr_interpolations(body &String) List[FstrExpr] {
	bytes := body.view_bytes()
	n := bytes.length()
	var found = List[FstrExpr]()
	var i = 0

	while i < n.to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping()).to_int()

		if b == 92 and i + 1 < n.to_int_wrapping() {
			is_scalar := (
				bytes.get((i + 1).to_uint64_wrapping()).to_int() == 117
				and i + 2 < n.to_int_wrapping()
				and bytes.get((i + 2).to_uint64_wrapping()).to_int() == 123
			)
			i += 2
			while (
				is_scalar and i < n.to_int_wrapping()
				and bytes.get((i - 1).to_uint64_wrapping()).to_int() != 125
			) {
				i += 1
			}
			continue
		}

		if b == 123 {
			close := interpolation_close(bytes, i)
			found.append(FstrExpr(i, close))
			i = close + 1
			continue
		}

		i += 1
	}

	return found
}

// The tree of one interpolation, its spans placed where the expression is written in
// the file: past the `f"` of the token that starts at `token_start`, and the text
// before it.
export fn fstr_expression(body &String, found &FstrExpr, file, token_start UInt32) Ast {
	var ast = parse_expr_source(body.slice(
		(found.open + 1).to_uint64_wrapping(), found.close.to_uint64_wrapping()
	))
	base := token_start + ((found.open + 3).to_uint32() or 0)

	for si in 0..ast.spans.length().to_int_wrapping() {
		at := ast.spans[si]
		ast.spans[si.to_uint64_wrapping()] = Span(file, base + at.start, base + at.end)
	}

	return ast
}

// The index of the `}` that closes the interpolation whose `{` is at `open`, or the
// length of `bytes` when none does. A text literal inside the expression
// (`f"{m["}"]}"`) hides its braces, as the lexer reads it.
fn interpolation_close(bytes &Bytes, open Int) Int {
	n := bytes.length()
	var depth = 1
	var j = open + 1

	while j < n.to_int_wrapping() {
		c := bytes.get(j.to_uint64_wrapping()).to_int()

		if c == 34 {
			j = skip_text_literal(bytes, j)
			continue
		}

		if c == 123 { depth += 1 }

		if c == 125 {
			depth -= 1
			if depth == 0 { return j }
		}

		j += 1
	}

	return n.to_int_wrapping()
}

// The index just past the text literal whose opening `"` is at `at`. A raw literal has
// no escapes; an `f` literal's own interpolations may hold literals too.
fn skip_text_literal(bytes &Bytes, at Int) Int {
	n := bytes.length()
	prefix := if at > 0 and (
		at < 2 or not is_ident_byte(bytes.get((at - 2).to_uint64_wrapping()).to_int())
	) {
		bytes.get((at - 1).to_uint64_wrapping()).to_int()
	} else {
		0
	}
	is_raw := prefix == 114
	is_fstr := prefix == 102
	var j = at + 1

	while j < n.to_int_wrapping() {
		c := bytes.get(j.to_uint64_wrapping()).to_int()
		if c == 34 { return j + 1 }

		if c == 92 and not is_raw {
			is_scalar := (
				j + 2 < n.to_int_wrapping()
				and bytes.get((j + 1).to_uint64_wrapping()).to_int() == 117
				and bytes.get((j + 2).to_uint64_wrapping()).to_int() == 123
			)
			j += 2
			while (
				is_scalar and j < n.to_int_wrapping()
				and bytes.get((j - 1).to_uint64_wrapping()).to_int() != 125
			) {
				j += 1
			}
			continue
		}

		if c == 123 and is_fstr {
			j = interpolation_close(bytes, j) + 1
			continue
		}

		j += 1
	}

	return n.to_int_wrapping()
}

fn is_ident_byte(c Int) Bool {
	return (
		(c >= 48 and c <= 57) or (c >= 65 and c <= 90) or c == 95
		or (c >= 97 and c <= 122)
	)
}
