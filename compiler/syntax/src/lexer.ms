// Zero-copy byte lexer scanning UTF-8 source text into a packed SoA TokenList. Supports
// decimal/hex/binary/octal ints, floats, plain/f/r single & multi-line strings, nested
// interpolations, comments, and all Manuscript operators and keywords.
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
	TK_ELLIPSIS,
	TK_ELSE,
	TK_ENUM,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_EXPORT,
	TK_EXTERN,
	TK_FALSE,
	TK_FIXTURE,
	TK_FLOAT,
	TK_FN,
	TK_FOR,
	TK_FSTRING,
	TK_GT,
	TK_GT_EQ,
	TK_IDENT,
	TK_IF,
	TK_IMPORT,
	TK_IN,
	TK_INT,
	TK_INTERFACE,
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
	TK_PERCENT_EQ,
	TK_PIPE,
	TK_PLUS,
	TK_PLUS_EQ,
	TK_QUESTION,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RETURN,
	TK_RPAREN,
	TK_RSTRING,
	TK_SELF,
	TK_SLASH,
	TK_SLASH_EQ,
	TK_STAR,
	TK_STAR_EQ,
	TK_STRING,
	TK_TEST,
	TK_THIN_ARROW,
	TK_TRUE,
	TK_TYPE,
	TK_UNDERSCORE,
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
	return (b >= 65 and b <= 90) or (b >= 97 and b <= 122) or b == 95 or b >= 128
}

fn is_digit(b UInt8) Bool => b >= 48 and b <= 57

fn is_hex_digit(b UInt8) Bool {
	return is_digit(b) or (b >= 65 and b <= 70) or (b >= 97 and b <= 102)
}

fn is_ident_cont(b UInt8) Bool => is_ident_start(b) or is_digit(b)

fn keyword_kind(word String) UInt8 {
	if word == "_" { return TK_UNDERSCORE }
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
	if word == "type" { return TK_TYPE }
	if word == "enum" { return TK_ENUM }
	if word == "match" { return TK_MATCH }
	if word == "for" { return TK_FOR }
	if word == "in" { return TK_IN }
	if word == "break" { return TK_BREAK }
	if word == "continue" { return TK_CONTINUE }
	if word == "null" { return TK_NULL }
	if word == "void" { return TK_VOID }
	if word == "extern" { return TK_EXTERN }
	if word == "interface" { return TK_INTERFACE }
	if word == "self" { return TK_SELF }
	if word == "test" { return TK_TEST }
	if word == "fixture" { return TK_FIXTURE }

	return TK_IDENT
}

fn peek_byte(bytes Bytes, pos Int) UInt8 {
	if pos >= bytes.length() { return 0 }
	return bytes.get(pos)
}

fn scan_string(
	bytes Bytes,
	start,
	open_pos Int,
	raw,
	interp,
	triple Bool,
	file UInt32,
	var diags List[Diagnostic],
) Int {
	n := bytes.length()
	var i = open_pos + (if triple { 3 } else { 1 })
	var closed = false

	while i < n {
		c := bytes.get(i)

		if not raw and c == 92 {
			// Escape sequence: skip backslash + next byte
			i += 2
			continue
		}

		if interp and not raw and c == 123 {
			// Nested `{ ... }` interpolation (respecting nested strings and braces)
			i = scan_interpolation(bytes, i + 1)
			continue
		}

		if c == 34 {
			if triple {
				if peek_byte(bytes, i + 1) == 34 and peek_byte(bytes, i + 2) == 34 {
					i += 3
					closed = true
					break
				}

				i += 1
				continue
			}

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
				Span(file, start.to_uint32() or 0, n.to_uint32() or 0),
				"unterminated string literal",
			)
		)
	}
	return i
}

fn scan_interpolation(bytes Bytes, start Int) Int {
	n := bytes.length()
	var i = start
	var depth = 1

	while i < n and depth > 0 {
		c := bytes.get(i)

		if c == 123 {
			depth += 1
			i += 1
		} else if c == 125 {
			depth -= 1
			i += 1
		} else if c == 34 {
			// Nested string literal inside interpolation
			i += 1

			while i < n {
				sc := bytes.get(i)

				if sc == 92 {
					i += 2
				} else if sc == 34 {
					i += 1
					break
				} else {
					i += 1
				}
			}
		} else {
			i += 1
		}
	}

	return i
}

fn scan_number(bytes Bytes, start Int) Int {
	n := bytes.length()
	var i = start

	if bytes.get(i) == 48 {
		nxt := peek_byte(bytes, i + 1)

		if nxt == 120 or nxt == 88 {
			i += 2
			while i < n and (is_hex_digit(bytes.get(i)) or bytes.get(i) == 95) {
				i += 1
			}
			return i
		}

		if nxt == 98 or nxt == 66 or nxt == 111 or nxt == 79 {
			i += 2
			while i < n and (is_digit(bytes.get(i)) or bytes.get(i) == 95) {
				i += 1
			}
			return i
		}
	}

	while i < n and (is_digit(bytes.get(i)) or bytes.get(i) == 95) {
		i += 1
	}

	// Fractional part: `.` followed by a digit (not `..` range!)
	if peek_byte(bytes, i) == 46 and is_digit(peek_byte(bytes, i + 1)) {
		i += 1
		while i < n and (is_digit(bytes.get(i)) or bytes.get(i) == 95) {
			i += 1
		}
	}

	// Scientific exponent: `e`/`E` with optional `+`/`-`
	ec := peek_byte(bytes, i)

	if ec == 101 or ec == 69 {
		var j = i + 1
		sc := peek_byte(bytes, j)
		if sc == 43 or sc == 45 { j += 1 }

		if is_digit(peek_byte(bytes, j)) {
			i = j
			while i < n and (is_digit(bytes.get(i)) or bytes.get(i) == 95) {
				i += 1
			}
		}
	}

	// Decimal literal suffix: `d` / `D`
	if peek_byte(bytes, i) == 100 or peek_byte(bytes, i) == 68 {
		i += 1
	}
	return i
}

fn is_float_span(bytes Bytes, start, end Int) Bool {
	if end - start >= 2 and bytes.get(start) == 48 {
		nxt := bytes.get(start + 1)
		if nxt == 120 or nxt == 88 or nxt == 98 or nxt == 66 or nxt == 111 or nxt == 79 {
			return false
		}
	}

	for i in start..end {
		c := bytes.get(i)
		if c == 46 or c == 101 or c == 69 or c == 100 or c == 68 { return true }
	}

	return false
}

export fn lex(file UInt32, source String) LexResult {
	bytes := source.view_bytes()
	n := bytes.length()
	var tokens = token_list_new()
	var diags = List[Diagnostic]()
	var i = 0

	while i < n {
		b := bytes.get(i)

		if b == 32 or b == 9 or b == 13 {
			i += 1
			continue
		}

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

		// Prefixed strings: f"...", r"...", f"""...""", r"""..."""
		if (b == 102 or b == 114) and peek_byte(bytes, i + 1) == 34 {
			start := i
			raw := b == 114
			interp := b == 102
			triple := peek_byte(bytes, i + 2) == 34 and peek_byte(bytes, i + 3) == 34
			i = scan_string(bytes, start, i + 1, raw, interp, triple, file, diags)

			kind := if raw { TK_RSTRING } else { TK_FSTRING }
			tokens.push(kind, start.to_uint32() or 0, i.to_uint32() or 0)
			continue
		}

		// Plain single or triple string literal
		if b == 34 {
			start := i
			triple := peek_byte(bytes, i + 1) == 34 and peek_byte(bytes, i + 2) == 34
			i = scan_string(bytes, start, i, false, false, triple, file, diags)
			tokens.push(TK_STRING, start.to_uint32() or 0, i.to_uint32() or 0)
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

		// Number literal (int or float)
		if is_digit(b) {
			start := i
			i = scan_number(bytes, i)

			kind := if is_float_span(bytes, start, i) { TK_FLOAT } else { TK_INT }
			tokens.push(kind, start.to_uint32() or 0, i.to_uint32() or 0)
			continue
		}

		// Three-character operator: ...
		next := peek_byte(bytes, i + 1)
		start := i.to_uint32() or 0

		if b == 46 and next == 46 and peek_byte(bytes, i + 2) == 46 {
			tokens.push(TK_ELLIPSIS, start, (i + 3).to_uint32() or 0)
			i += 3
			continue
		}

		// Two-character operators
		two_kind := two_byte_kind(b, next)

		if two_kind != TK_INVALID {
			tokens.push(two_kind, start, (i + 2).to_uint32() or 0)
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
					has_end: true,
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

fn two_byte_kind(b, next UInt8) UInt8 {
	if b == 58 and next == 61 { return TK_COLON_EQ }
	if b == 61 and next == 62 { return TK_ARROW }
	if b == 45 and next == 62 { return TK_THIN_ARROW }
	if b == 61 and next == 61 { return TK_EQ_EQ }
	if b == 33 and next == 61 { return TK_BANG_EQ }
	if b == 60 and next == 61 { return TK_LT_EQ }
	if b == 62 and next == 61 { return TK_GT_EQ }
	if b == 43 and next == 61 { return TK_PLUS_EQ }
	if b == 45 and next == 61 { return TK_MINUS_EQ }
	if b == 42 and next == 61 { return TK_STAR_EQ }
	if b == 47 and next == 61 { return TK_SLASH_EQ }
	if b == 37 and next == 61 { return TK_PERCENT_EQ }
	if b == 46 and next == 46 { return TK_DOT_DOT }

	return TK_INVALID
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
