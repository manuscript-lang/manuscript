// The hover text of a declaration: its header as written, the keyword of a type, and
// the comment above it.
import (
	Position, line_starts, position_at from "./text.ms",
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
)

// Where the header of a function declared at `start` ends: before its body or, with
// none, at the end of its line.
fn header_end(source String, start Int) Int {
	tokens := lex(0, source).tokens
	var depth = 0

	for i in 0..tokens.kinds.length() {
		if tokens.starts[i].to_int() < start { continue }

		kind := tokens.kinds[i]
		if kind == TK_LPAREN or kind == TK_LBRACKET { depth += 1 }
		if kind == TK_RPAREN or kind == TK_RBRACKET { depth -= 1 }
		if depth > 0 { continue }
		if kind == TK_LBRACE or kind == TK_ARROW or kind == TK_NEWLINE or kind == TK_EOF {
			return tokens.starts[i].to_int()
		}
	}

	return source.length()
}

// The text of a type's hover: its keyword and name, with the type parameters that
// follow the name.
fn type_header(source String, ast Ast, decl UInt32, name_start Int) String {
	tag := ast.tag(decl)
	keyword := if tag == NK_ENUM_DECL {
		"enum"
	} else if tag == NK_INTERFACE_DECL {
		"interface"
	} else {
		"type"
	}
	var end = name_start + ast.strings.get(ast.lhs(decl)).length()

	if source.slice(end, end + 1) == "[" {
		close := end + (source.slice(end, source.length()).index_of("]") or 0)
		end = close + 1
	}

	return f"{keyword} {source.slice(name_start, end)}"
}

// The hover of the top-level declaration whose name starts at `at`: its header and the
// comment above it.
export fn declaration_text(source String, ast Ast, at Int) String? {
	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		tag := ast.tag(decl)
		var start = span.start.to_int()
		if start >= 7 and source.slice(start - 7, start) == "export " {
			start -= 7
		}

		var header = ""

		if tag == NK_FN_DECL {
			header = source.slice(start, header_end(source, start)).trim().clone()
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
