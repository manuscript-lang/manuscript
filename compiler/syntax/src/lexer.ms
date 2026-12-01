// Zero-copy byte lexer scanning UTF-8 source text into a packed SoA TokenList.
import (
	Bytes from "@std/bytes.ms",

	Diagnostic, Span from "./span.ms",
	TK_AMP,
	TK_AND,
	TK_ARROW,
	TK_BANG,
	TK_BANG_EQ,
	TK_BREAK,
	TK_COLON,
	TK_COLON_EQ,
	TK_COMMA,
	TK_CONTINUE,
	TK_DOT,
	TK_DOT_DOT,
	TK_ELSE,
	TK_ENUM,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_EXPORT,
	TK_FALSE,
	TK_FN,
	TK_FOR,
	TK_FROM,
	TK_GT,
	TK_GT_EQ,
	TK_IDENT,
	TK_IF,
	TK_IMPORT,
	TK_IN,
	TK_INT,
	TK_INVALID,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_LT,
	TK_LT_EQ,
	TK_MATCH,
	TK_MINUS,
	TK_MINUS_EQ,
	TK_NEWLINE,
	TK_NOT,
	TK_NULL,
	TK_OR,
	TK_PERCENT,
	TK_PIPE,
	TK_PLUS,
	TK_PLUS_EQ,
	TK_QUESTION,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RETURN,
	TK_RPAREN,
	TK_SLASH,
	TK_STAR,
	TK_STRING,
	TK_TRUE,
	TK_TYPE,
	TK_VAR,
	TK_VOID,
	TK_WHILE,
	TokenList,
	token_list_new from "./token.ms",
)

export type LexResult {
	tokens TokenList
	diags List[Diagnostic]
}

fn is_ident_start(b UInt8) Bool {
	return (b >= 65 and b <= 90) or (b >= 97 and b <= 122) or b == 95
}

fn is_digit(b UInt8) Bool {
	return b >= 48 and b <= 57
}

fn is_ident_cont(b UInt8) Bool {
	return is_ident_start(b) or is_digit(b)
}

fn keyword_kind(word String) UInt8 {
	if word == "fn" { return TK_FN }
	if word == "return" { return TK_RETURN }
	if word == "var" { return TK_VAR }
	if word == "if" { return TK_IF }
	if word == "else" { return TK_ELSE }
	if word == "while" { return TK_WHILE }
	if word == "true" { return TK_TRUE }
	if word == "false" { return TK_FALSE }
	if word == "and" { return TK_AND }
	if word == "or" { return TK_OR }
	if word == "not" { return TK_NOT }
	if word == "export" { return TK_EXPORT }
	if word == "import" { return TK_IMPORT }
	if word == "from" { return TK_FROM }
	if word == "type" { return TK_TYPE }
	if word == "enum" { return TK_ENUM }
	if word == "match" { return TK_MATCH }
	if word == "for" { return TK_FOR }
	if word == "in" { return TK_IN }
	if word == "break" { return TK_BREAK }
	if word == "continue" { return TK_CONTINUE }
	if word == "null" { return TK_NULL }
	if word == "void" { return TK_VOID }

	return TK_IDENT
}

fn peek_byte(bytes Bytes, pos Int) UInt8 {
	if pos >= bytes.length() { return 0 }
	return bytes.get(pos)
}

export fn lex(file UInt32, source String) LexResult {
	bytes := source.view_bytes()
	n := bytes.length()
	var tokens = token_list_new()
	var diags = List[Diagnostic]()
	var i = 0

	while i < n {
		b := bytes.get(i)

		// Spaces, tabs, CR
		if b == 32 or b == 9 or b == 13 {
			i += 1
			continue
		}

		// Newline
		if b == 10 {
			tokens.push(TK_NEWLINE, i.to_uint32() or 0, (i + 1).to_uint32() or 0)
			i += 1
			continue
		}

		// Line comment //
		if b == 47 and peek_byte(bytes, i + 1) == 47 {
			i += 2
			while i < n and bytes.get(i) != 10 {
				i += 1
			}
			continue
		}

		// Block comment /* ... */
		if b == 47 and peek_byte(bytes, i + 1) == 42 {
			start := i
			i += 2

			var closed = false

			while i + 1 < n {
				if bytes.get(i) == 42 and bytes.get(i + 1) == 47 {
					i += 2
					closed = true
					break
				}

				i += 1
			}

			if not closed {
				i = n
				diags.append(
					Diagnostic(
						"parse",
						Span(
							file,
							start.to_uint32() or 0,
							n.to_uint32() or 0,
						),
						"unterminated block comment",
					)
				)
			}

			continue
		}

		// Identifier or keyword
		if is_ident_start(b) {
			start := i
			i += 1
			while i < n and is_ident_cont(bytes.get(i)) {
				i += 1
			}

			word := source.view(start, i)
			tokens.push(keyword_kind(word), start.to_uint32() or 0, i.to_uint32() or 0)
			continue
		}

		// Integer literal
		if is_digit(b) {
			start := i
			i += 1
			while i < n and (is_digit(bytes.get(i)) or bytes.get(i) == 95) {
				i += 1
			}
			tokens.push(TK_INT, start.to_uint32() or 0, i.to_uint32() or 0)
			continue
		}

		// Plain string literal "..."
		if b == 34 {
			start := i
			i += 1

			var closed = false

			while i < n {
				c := bytes.get(i)

				if c == 92 {
					i += 2
					continue
				}

				if c == 34 {
					i += 1
					closed = true
					break
				}

				i += 1
			}

			if not closed {
				diags.append(
					Diagnostic(
						"parse",
						Span(
							file,
							start.to_uint32() or 0,
							n.to_uint32() or 0,
						),
						"unterminated string literal",
					)
				)
			}
			tokens.push(TK_STRING, start.to_uint32() or 0, i.to_uint32() or 0)
			continue
		}

		// Two-character operators
		next := peek_byte(bytes, i + 1)
		start := i.to_uint32() or 0
		two := (i + 2).to_uint32() or 0

		if b == 58 and next == 61 {
			tokens.push(TK_COLON_EQ, start, two)
			i += 2
			continue
		}

		if b == 61 and next == 62 {
			tokens.push(TK_ARROW, start, two)
			i += 2
			continue
		}

		if b == 61 and next == 61 {
			tokens.push(TK_EQ_EQ, start, two)
			i += 2
			continue
		}

		if b == 33 and next == 61 {
			tokens.push(TK_BANG_EQ, start, two)
			i += 2
			continue
		}

		if b == 60 and next == 61 {
			tokens.push(TK_LT_EQ, start, two)
			i += 2
			continue
		}

		if b == 62 and next == 61 {
			tokens.push(TK_GT_EQ, start, two)
			i += 2
			continue
		}

		if b == 43 and next == 61 {
			tokens.push(TK_PLUS_EQ, start, two)
			i += 2
			continue
		}

		if b == 45 and next == 61 {
			tokens.push(TK_MINUS_EQ, start, two)
			i += 2
			continue
		}

		if b == 46 and next == 46 {
			tokens.push(TK_DOT_DOT, start, two)
			i += 2
			continue
		}

		// Single-character punctuation & operators
		one := (i + 1).to_uint32() or 0
		kind := single_byte_kind(b)
		if kind == TK_INVALID {
			diags.append(
				Diagnostic(
					"parse",
					Span(file, start, one),
					"unexpected character",
				)
			)
		}
		tokens.push(kind, start, one)
		i += 1
	}

	eof := n.to_uint32() or 0
	tokens.push(TK_EOF, eof, eof)
	return LexResult(tokens, diags)
}

fn single_byte_kind(b UInt8) UInt8 {
	if b == 40 { return TK_LPAREN }
	if b == 41 { return TK_RPAREN }
	if b == 123 { return TK_LBRACE }
	if b == 125 { return TK_RBRACE }
	if b == 91 { return TK_LBRACKET }
	if b == 93 { return TK_RBRACKET }
	if b == 44 { return TK_COMMA }
	if b == 46 { return TK_DOT }
	if b == 58 { return TK_COLON }
	if b == 61 { return TK_EQ }
	if b == 60 { return TK_LT }
	if b == 62 { return TK_GT }
	if b == 43 { return TK_PLUS }
	if b == 45 { return TK_MINUS }
	if b == 42 { return TK_STAR }
	if b == 47 { return TK_SLASH }
	if b == 37 { return TK_PERCENT }
	if b == 63 { return TK_QUESTION }
	if b == 33 { return TK_BANG }
	if b == 38 { return TK_AMP }
	if b == 124 { return TK_PIPE }

	return TK_INVALID
}
