// The hover text of a declaration: its header as written, the keyword of a type, and
// the comment above it.
import (
	line_starts, position_at from "./text.ms",
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	TK_ARROW,
	TK_EOF,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACKET,
	TK_RPAREN from "@syntax/token.ms",
	declaration_comment from "@tooling/doc_comment.ms",
	find_name from "@tooling/occurrences.ms",
)

// Where the header of a function declared at `start` ends: before its body or, with
// none, at the end of its line.
fn header_end(source &String, start Int) Int {
	tokens := lex(0, source).tokens
	var depth = 0

	for i in 0..tokens.kinds.length().to_int_wrapping() {
		if tokens.starts[i].to_int() < start { continue }

		kind := tokens.kinds[i]
		if kind == TK_LPAREN or kind == TK_LBRACKET { depth += 1 }
		if kind == TK_RPAREN or kind == TK_RBRACKET { depth -= 1 }
		if depth > 0 { continue }
		if kind == TK_LBRACE or kind == TK_ARROW or kind == TK_NEWLINE or kind == TK_EOF {
			return tokens.starts[i].to_int()
		}
	}

	return source.length().to_int_wrapping()
}

// The text of a type's hover: its keyword and name, with the type parameters that
// follow the name.
fn type_header(source &String, ast &Ast, decl UInt32, name_start Int) String {
	tag := ast.tag(decl)
	keyword := if tag == NK_ENUM_DECL {
		"enum"
	} else if tag == NK_INTERFACE_DECL {
		"interface"
	} else {
		"type"
	}
	var end = name_start + ast.strings.get(ast.lhs(decl)).length().to_int_wrapping()

	if source.slice(end.to_uint64_wrapping(), (end + 1).to_uint64_wrapping()) == "[" {
		close := (
			end
			+ (
				(
					source.slice(
						end.to_uint64_wrapping(), source.length()
					).index_of("]")
					or 0
				).to_int_wrapping()
			)
		)
		end = close + 1
	}

	return f"{keyword} {source.slice(name_start.to_uint64_wrapping(), end.to_uint64_wrapping())}"
}

// The hover of the top-level declaration whose name starts at `at`: its header and the
// comment above it.
export fn declaration_text(source &String, ast &Ast, at Int) String? {
	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		tag := ast.tag(decl)
		var start = span.start.to_int()
		if (
			start >= 7
			and source.slice(
				(start - 7).to_uint64_wrapping(), start.to_uint64_wrapping()
			) == "export "
		) {
			start -= 7
		}

		var header = ""

		if tag == NK_FN_DECL {
			header = source.slice(
				start.to_uint64_wrapping(),
				header_end(source, start).to_uint64_wrapping()
			).trim().clone()
		} else if tag == NK_CONST_DECL {
			return null
		} else {
			header = type_header(source, ast, decl, at)
		}

		starts := line_starts(source)
		line := position_at(source, starts, start).line + 1
		docs := declaration_comment(source, start, line)
		text := f"```manuscript\n{header}\n```"
		return if docs.is_empty() { text } else { f"{text}\n\n{docs}" }
	}

	return null
}

// The hover of the top-level constant whose name starts at `at`, shown as `name Type`
// (`shown`), with the comment above it.
export fn constant_declaration(source &String, ast &Ast, at Int, shown &String) String {
	var docs = ""

	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		var start = span.start.to_int()
		if (
			start >= 7
			and source.slice(
				(start - 7).to_uint64_wrapping(), start.to_uint64_wrapping()
			) == "export "
		) {
			start -= 7
		}

		line := position_at(source, line_starts(source), start).line + 1
		docs = declaration_comment(source, start, line)
	}

	text := f"```manuscript\n{shown}\n```"
	return if docs.is_empty() { text } else { f"{text}\n\n{docs}" }
}

// `text` with each whole word `from` written as `to`.
export fn replace_word(text, from, to &String) String {
	var out = text.clone()
	var at = find_name(out, 0, from)

	while at >= 0 {
		out = (
			out.slice(0, at.to_uint64_wrapping())
			+ to
			+ out.slice(
				(at + from.length().to_int_wrapping()).to_uint64_wrapping(),
				out.length()
			)
		)
		at = find_name(out, at + to.length().to_int_wrapping(), from)
	}

	return out
}

// The hover of an operation an `...Operations` interface lists, shown for `receiver`:
// `fn starts_with(prefix String) Bool` reads `fn String.starts_with(prefix String) Bool`,
// and `T` stands for the receiver. With an empty `receiver` the line is shown as
// written.
export fn operation_text(source &String, name_start Int, receiver &String) String {
	var line_start = name_start
	while (
		line_start > 0
		and source.slice(
			(line_start - 1).to_uint64_wrapping(), line_start.to_uint64_wrapping()
		) != "\n"
	) {
		line_start -= 1
	}

	written := source.slice(
		line_start.to_uint64_wrapping(),
		header_end(source, line_start).to_uint64_wrapping()
	).trim().clone()
	fn_at := find_name(written, 0, "fn")
	var header = written.clone()

	if fn_at >= 0 and not receiver.is_empty() {
		modes := written.slice(0, fn_at.to_uint64_wrapping()).trim()
		rest := written.slice((fn_at + 3).to_uint64_wrapping(), written.length())
		header = if modes.is_empty() {
			f"fn {receiver}.{rest}"
		} else {
			f"fn {modes} {receiver}.{rest}"
		}
	}

	line := position_at(source, line_starts(source), line_start).line + 1
	docs := declaration_comment(source, line_start, line)
	shown := if receiver.is_empty() {
		header
	} else {
		replace_word(header, "T", receiver)
	}
	text := f"```manuscript\n{shown}\n```"
	return if docs.is_empty() { text } else { f"{text}\n\n{docs}" }
}

// What follows the name of the function declared at `name_start`, up to its body:
// `(p Point) Int`.
export fn function_detail(source &String, name_start Int, name &String) String {
	from := name_start + name.length().to_int_wrapping()
	return source.slice(
		from.to_uint64_wrapping(), header_end(source, name_start).to_uint64_wrapping()
	).trim().clone()
}
