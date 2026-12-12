// `textDocument/semanticTokens/full`: every token of the text classified from its
// lexeme and, for names, from what the occurrence index says they denote. Port of
// src/lsp/lsp_semantic.c; like it, text that lexes loses its comments.
import (
	SemanticTokens, encode from "./protocol.ms",
	line_starts, position_at from "./text.ms",
	Ast, NK_CONST_DECL, NK_FN_DECL from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_COLON,
	TK_COMMA,
	TK_DOT,
	TK_FLOAT,
	TK_FN,
	TK_FROM,
	TK_FSTRING,
	TK_IDENT,
	TK_INT,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_NULL,
	TK_RBRACKET,
	TK_RSTRING,
	TK_STRING,
	TK_UNDERSCORE,
	TK_VAR,
	TokenList from "@syntax/token.ms",
	OCC_CASE,
	OCC_FIELD,
	OCC_IMPORT,
	OCC_METHOD,
	OCC_PARAM,
	OCC_TOP,
	OCC_TYPE_PARAM,
	Occurrence,
	occurrences from "@tooling/occurrences.ms",
)

// The token types of the legend the server announces, by index.
KEYWORD Int := 0
VARIABLE Int := 1
NUMBER Int := 2
STRING Int := 3
FUNCTION Int := 5
TYPE Int := 6
PROPERTY Int := 7
PARAMETER Int := 8
ENUM_MEMBER Int := 9
TYPE_PARAMETER Int := 10

fn is_capitalized(name &String) Bool {
	first := name.view_bytes().get(0)
	return first >= 65 and first <= 90
}

fn is_keyword(kind UInt8) Bool {
	return kind >= 10 and kind <= 37 and kind != TK_FROM and kind != TK_NULL
}

fn word(source &String, tokens &TokenList, i Int) String {
	if i < 0 or i >= tokens.kinds.length().to_int_wrapping() { return "" }
	return source.slice(
		tokens.starts[i].to_int().to_uint64_wrapping(),
		tokens.ends[i].to_int().to_uint64_wrapping()
	)
}

// The first token after `i` that is not a line break, or -1.
fn next_token(tokens &TokenList, i Int) Int {
	var at = i + 1
	while (
		at < tokens.kinds.length().to_int_wrapping() and tokens.kinds[at] == TK_NEWLINE
	) {
		at += 1
	}
	return if at < tokens.kinds.length().to_int_wrapping() { at } else { -1 }
}

// What a top-level declaration written at `at` is: a function, a constant or a type.
fn top_kind(ast &Ast, at Int) Int {
	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		tag := ast.tag(decl)
		if tag == NK_FN_DECL { return FUNCTION }
		if tag == NK_CONST_DECL { return VARIABLE }

		return TYPE
	}

	return VARIABLE
}

// Whether the name at token `i` of `fn [mode] Name` is a receiver: `.` or type
// parameters and then `.` follow it.
fn is_receiver(source &String, tokens &TokenList, i Int) Bool {
	var at = next_token(tokens, i)

	if at >= 0 and tokens.kinds[at] == TK_LBRACKET {
		var depth = 0

		while at >= 0 and at < tokens.kinds.length().to_int_wrapping() {
			if tokens.kinds[at] == TK_LBRACKET { depth += 1 }
			if tokens.kinds[at] == TK_RBRACKET { depth -= 1 }
			at += 1
			if depth == 0 { break }
		}
	}

	return (
		at >= 0 and at < tokens.kinds.length().to_int_wrapping()
		and tokens.kinds[at] == TK_DOT
	)
}

// Whether token `i` follows `fn`, with a mode word between at most.
fn follows_fn(source &String, tokens &TokenList, i Int) Bool {
	if i >= 1 and tokens.kinds[i - 1] == TK_FN { return true }

	if i >= 2 and tokens.kinds[i - 2] == TK_FN {
		mode := word(source, tokens, i - 1)
		return mode == "var" or mode == "move" or mode == "hold"
	}

	return false
}

// `move` and `hold` are keywords only before a name, `var` or `fn`.
fn is_mode_keyword(source &String, tokens &TokenList, i Int) Bool {
	text := word(source, tokens, i)
	if text != "move" and text != "hold" and text != "opaque" { return false }

	at := next_token(tokens, i)
	if at < 0 { return false }

	if text == "opaque" {
		following := word(source, tokens, at)
		return following == "type" or following == "enum"
	}

	return (
		tokens.kinds[at] == TK_IDENT or tokens.kinds[at] == TK_VAR
		or tokens.kinds[at] == TK_FN
	)
}

// The legend index of the name at token `i`.
fn name_kind(
	source &String, tokens &TokenList, i Int, ast &Ast, known &Map[Int, Occurrence]
) Int {
	name := word(source, tokens, i)
	at := tokens.starts[i].to_int()
	if follows_fn(source, tokens, i) {
		return if is_receiver(source, tokens, i) { TYPE } else { FUNCTION }
	}
	if i >= 1 and (tokens.kinds[i - 1] == 24 or tokens.kinds[i - 1] == 25) {
		return TYPE
	}

	next := next_token(tokens, i)
	called := next >= 0 and tokens.kinds[next] == TK_LPAREN
	after_dot := i >= 1 and tokens.kinds[i - 1] == TK_DOT
	found := known.get(at)

	if found != null {
		if found.kind == OCC_PARAM { return PARAMETER }
		if found.kind == OCC_FIELD { return PROPERTY }
		if found.kind == OCC_CASE { return ENUM_MEMBER }
		if found.kind == OCC_TYPE_PARAM { return TYPE_PARAMETER }
		if found.kind == OCC_METHOD { return FUNCTION }
		if found.kind == OCC_IMPORT {
			return if is_capitalized(name) { TYPE } else { FUNCTION }
		}

		if found.kind == OCC_TOP {
			if found.def_start < 0 { return TYPE }
			return top_kind(ast, found.def_start)
		}

		return VARIABLE
	}

	if after_dot {
		// `Kind.Dark`: a capitalized name after a capitalized one is an enum case.
		before := word(source, tokens, i - 2)
		if (
			not before.is_empty() and is_capitalized(before) and is_capitalized(name)
			and not called
		) {
			return ENUM_MEMBER
		}

		return if called { FUNCTION } else { PROPERTY }
	}

	// A named argument: `name:` right after `(` or `,`.
	if (
		next >= 0 and tokens.kinds[next] == TK_COLON and i >= 1
		and (tokens.kinds[i - 1] == TK_LPAREN or tokens.kinds[i - 1] == TK_COMMA)
	) {
		return PROPERTY
	}
	if is_capitalized(name) { return TYPE }
	if called { return FUNCTION }

	return VARIABLE
}

// The `textDocument/semanticTokens/full` result.
export fn semantic_tokens(source &String) String {
	tokens := lex(0, source).tokens
	ast := parse(0, source)
	var known = Map[Int, Occurrence]()
	for item in occurrences(ast, source) {
		known[item.start] = item.clone()
	}

	starts := line_starts(source)
	var out = List[Int]()
	var line = 0
	var character = 0

	for i in 0..tokens.kinds.length().to_int_wrapping() {
		kind := tokens.kinds[i]
		var legend = -1

		if kind == TK_INT or kind == TK_FLOAT {
			legend = NUMBER
		} else if kind == TK_STRING or kind == TK_FSTRING or kind == TK_RSTRING {
			legend = STRING
		} else if kind == TK_IDENT and not is_mode_keyword(source, tokens, i) {
			legend = name_kind(source, tokens, i, ast, known)
		} else if kind == TK_IDENT or kind == TK_UNDERSCORE {
			legend = if kind == TK_UNDERSCORE { VARIABLE } else { KEYWORD }
		} else if is_keyword(kind) {
			legend = KEYWORD
		} else if kind == TK_FROM or kind == TK_NULL {
			legend = VARIABLE
		}

		if legend < 0 { continue }

		// A token that spans lines is reported one line at a time.
		var from = tokens.starts[i].to_int()
		stop := tokens.ends[i].to_int()

		while from < stop {
			var cut = from
			while (
				cut < stop
				and source.slice(
					cut.to_uint64_wrapping(), (cut + 1).to_uint64_wrapping()
				) != "\n"
			) {
				cut += 1
			}

			var body = cut
			if (
				body > from
				and source.slice(
					(body - 1).to_uint64_wrapping(), body.to_uint64_wrapping()
				) == "\r"
			) {
				body -= 1
			}

			begin := position_at(source, starts, from)
			finish := position_at(source, starts, body)

			if finish.character > begin.character {
				delta := if begin.line == line { begin.character - character } else { begin.character }
				out.extend(
					[
						begin.line - line, delta, finish.character - begin.character,
						legend, 0
					]
				)
				line = begin.line
				character = begin.character
			}

			from = cut + 1
		}
	}

	return encode(SemanticTokens(out))
}
