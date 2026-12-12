// Zero-copy byte lexer scanning UTF-8 source text into a packed SoA TokenList.
// Stops on the first lexical diagnostic and matches src/compiler/syntax/lex*.c parity.
import (
	Bytes from "@std/bytes.ms",

	BRACE_HINT,
	COMMENT_BIDI,
	COMMENT_CR,
	INVALID_UTF8,
	TEXT_BIDI,
	TEXT_PLAIN_BRACE,
	TEXT_UNMATCHED_BRACE,
	ascii_char,
	hex_digit_value,
	is_bidi_control,
	lex_character_hint,
	lex_closer_of,
	quote_rune_at,
	utf8_invalid_at from "./lex_helpers.ms",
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
	TK_AMP_EQ,
	TK_CARET,
	TK_CARET_EQ,
	TK_PIPE_EQ,
	TK_SHL,
	TK_SHL_EQ,
	TK_SHR,
	TK_SHR_EQ,
	TK_TILDE,
	TK_USHR,
	TK_USHR_EQ,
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

type Lexer {
	file UInt32
	source String
	bytes Bytes
	pos, line, col Int
	at_line_start Bool
	tokens TokenList
	diags List[Diagnostic]
	delims List[UInt8]
	delim_lines List[Int]
	delim_cols List[Int]
	// The first opener a declaration at the margin cut off, which is reported at the
	// end of the file like any unterminated delimiter.
	has_lost Bool
	lost_open UInt8
	lost_line, lost_col Int
	failed, open_at_end Bool
}

fn is_ident_start(b UInt8) Bool {
	return (b >= 65 and b <= 90) or (b >= 97 and b <= 122) or b == 95
}

fn is_digit(b UInt8) Bool => b >= 48 and b <= 57

fn is_binary_digit(b UInt8) Bool => b == 48 or b == 49

fn is_hex_digit(b UInt8) Bool {
	return is_digit(b) or (b >= 65 and b <= 70) or (b >= 97 and b <= 102)
}

fn is_ident_cont(b UInt8) Bool => is_ident_start(b) or is_digit(b)

fn is_graphic(b UInt8) Bool => b > 32 and b < 127

fn is_simple_escape(b UInt8) Bool {
	return (
		b == 34 or b == 92 or b == 110 or b == 114 or b == 116 or b == 123 or b == 125
	)
}

// Keywords are at most nine bytes, so the word's length picks the few it can be.
fn keyword_kind(word &String) UInt8 {
	n := word.length()
	if n > 9 { return TK_IDENT }

	if n == 1 {
		if word == "_" { return TK_UNDERSCORE }
	}

	if n == 2 {
		if word == "fn" { return TK_FN }
		if word == "if" { return TK_IF }
		if word == "or" { return TK_OR }
		if word == "in" { return TK_IN }
	}

	if n == 3 {
		if word == "var" { return TK_VAR }
		if word == "and" { return TK_AND }
		if word == "not" { return TK_NOT }
		if word == "for" { return TK_FOR }
	}

	if n == 4 {
		if word == "else" { return TK_ELSE }
		if word == "true" { return TK_TRUE }
		if word == "type" { return TK_TYPE }
		if word == "enum" { return TK_ENUM }
		if word == "null" { return TK_NULL }
		if word == "void" { return TK_VOID }
		if word == "self" { return TK_SELF }
		if word == "test" { return TK_TEST }
	}

	if n == 5 {
		if word == "while" { return TK_WHILE }
		if word == "false" { return TK_FALSE }
		if word == "match" { return TK_MATCH }
		if word == "break" { return TK_BREAK }
	}

	if n == 6 {
		if word == "return" { return TK_RETURN }
		if word == "export" { return TK_EXPORT }
		if word == "import" { return TK_IMPORT }
		if word == "extern" { return TK_EXTERN }
	}

	if n == 7 {
		if word == "fixture" { return TK_FIXTURE }
	}
	if n == 8 {
		if word == "continue" { return TK_CONTINUE }
	}
	if n == 9 {
		if word == "interface" { return TK_INTERFACE }
	}
	return TK_IDENT
}

fn Lexer.peek_at(offset Int) UInt8 {
	if offset < 0 or offset >= self.bytes.length().to_int_wrapping() { return 0 }
	return self.bytes.get(offset.to_uint64_wrapping())
}

fn var Lexer.advance() UInt8 {
	b := self.bytes.get(self.pos.to_uint64_wrapping())
	self.pos += 1

	if b == 10 {
		self.line += 1
		self.col = 1
		self.at_line_start = true
	} else if b == 9 and self.at_line_start {
		self.col += 4
	} else {
		self.col += 1
		if b != 32 and b != 9 { self.at_line_start = false }
	}

	return b
}

fn var Lexer.fail_at(offset Int, message &String, code &String = "MS1000") Void {
	if self.failed { return }

	off := offset.to_uint32() or 0
	self.diags.append(Diagnostic(
		"parse", Span(self.file, off, off), message.clone(), code: code.clone()
	))
	self.failed = true
}

fn var Lexer.fail(message &String, code &String = "MS1000") Void {
	self.fail_at(self.pos, message, code)
}

fn var Lexer.fail_char(
	offset Int, message &String, fix_rep &String?, code &String = "MS1000"
) Void {
	if self.failed { return }

	lo := offset.to_uint32() or 0
	hi := (offset + 1).to_uint32() or 0
	sp := Span(self.file, lo, hi)

	if fix_rep != null {
		self.diags.append(Diagnostic(
			"parse", sp.clone(), message.clone(), code: code.clone(), has_end: true,
			has_fix: true, fix_span: sp, fix_replacement: fix_rep.clone()
		))
	} else {
		self.diags.append(
			Diagnostic(
				"parse", sp, message.clone(), code: code.clone(), has_end: true
			)
		)
	}

	self.failed = true
}

fn var Lexer.fail_range(start, end Int, message &String, code &String = "MS1000") Void {
	if self.failed { return }

	lo := start.to_uint32() or 0
	hi := end.to_uint32() or 0
	self.diags.append(Diagnostic(
		"parse", Span(self.file, lo, hi), message.clone(), code: code.clone(),
		has_end: true
	))
	self.failed = true
}

fn Lexer.last_tok_kind() UInt8 {
	if self.tokens.length() == 0 { return TK_INVALID }
	return self.tokens.kinds[self.tokens.length() - 1]
}

fn Lexer.bang_is_result_suffix() Bool {
	if self.pos == 0 or self.tokens.length() == 0 { return false }

	last := self.last_tok_kind()
	before := self.bytes.get((self.pos - 1).to_uint64_wrapping())
	after_type := (
		last == TK_IDENT or last == TK_RBRACKET or last == TK_RPAREN
		or last == TK_QUESTION or last == TK_BANG
	)
	if not after_type { return false }

	return (
		is_ident_cont(before) or before == 93 or before == 41 or before == 63
		or before == 33
	)
}

fn Lexer.trailing_semicolon() Bool {
	n := self.bytes.length()
	var i = self.pos + 1
	while (
		i < n.to_int_wrapping()
		and (
			self.bytes.get(i.to_uint64_wrapping()) == 32
			or self.bytes.get(i.to_uint64_wrapping()) == 9
		)
	) {
		i += 1
	}
	if i >= n.to_int_wrapping() or self.bytes.get(i.to_uint64_wrapping()) == 10 {
		return true
	}
	if self.bytes.get(i.to_uint64_wrapping()) == 47 and self.peek_at(i + 1) == 47 {
		return true
	}
	if (
		self.bytes.get(i.to_uint64_wrapping()) == 13
		and (
			i + 1 >= n.to_int_wrapping()
			or self.bytes.get((i + 1).to_uint64_wrapping()) == 10
		)
	) {
		return true
	}

	return false
}

fn var Lexer.fail_unexpected_char(b UInt8) Void {
	if b >= 128 {
		quoted := quote_rune_at(self.bytes, self.source, self.pos)
		self.fail(
			f"unexpected source character {quoted}; non-ASCII characters are only allowed inside text and comments, and identifiers are ASCII"
		)
		return
	}

	quoted := quote_rune_at(self.bytes, self.source, self.pos)
	var rep String? = null

	if b == 59 and self.trailing_semicolon() {
		rep = ""
	} else if b == 33 {
		rep = "not "
	} else if b == 35 {
		rep = "//"
	}

	hint := lex_character_hint(b)
	self.fail_char(self.pos, f"unexpected source character {quoted}{hint}", rep)
}

fn var Lexer.open_delim(b UInt8) Void {
	self.delims.append(b)
	self.delim_lines.append(self.line)
	self.delim_cols.append(self.col)
}

fn var Lexer.close_delim(b UInt8) Bool {
	if self.delims.is_empty() {
		ch := ascii_char(b)
		self.fail_char(
			self.pos,
			f"unmatched closing delimiter '{ch}'; remove it or add the matching opener before it",
			null,
		)
		return false
	}

	top := self.delims.length().to_int_wrapping() - 1
	open := self.delims[top]
	expected := lex_closer_of(open)

	if b != expected {
		ch := ascii_char(b)
		och := ascii_char(open)
		ech := ascii_char(expected)
		ol := self.delim_lines[top]
		oc := self.delim_cols[top]
		self.fail(
			f"mismatched closing delimiter '{ch}'; the '{och}' opened at line {ol}:{oc} needs '{ech}'"
		)
		return false
	}

	void self.delims.pop()
	void self.delim_lines.pop()
	void self.delim_cols.pop()
	return true
}

// A run of bytes with no newline or tab: the position and column move together, so a
// comment, an identifier or a run of spaces is one step instead of one per byte.
fn var Lexer.skip_plain(to Int) Void {
	self.col += to - self.pos
	self.pos = to
}

fn var Lexer.skip_line_comment() Void {
	n := self.bytes.length()
	var i = self.pos

	while i < n.to_int_wrapping() {
		b := self.bytes.get(i.to_uint64_wrapping())
		if b == 10 { break }

		if b == 13 and self.peek_at(i + 1) != 10 {
			self.skip_plain(i)
			self.fail(COMMENT_CR)
			return
		}

		if b == 226 and is_bidi_control(self.bytes, i) {
			self.skip_plain(i)
			self.fail(COMMENT_BIDI)
			return
		}

		i += 1
	}

	self.skip_plain(i)
}

fn var Lexer.skip_block_comment() Void {
	open_off := self.pos
	n := self.bytes.length()
	void self.advance()
	void self.advance()

	var closed = false

	while self.pos < n.to_int_wrapping() {
		b := self.bytes.get(self.pos.to_uint64_wrapping())

		if b == 42 and self.peek_at(self.pos + 1) == 47 {
			void self.advance()
			void self.advance()
			closed = true
			break
		}

		if b == 47 and self.peek_at(self.pos + 1) == 42 {
			self.fail("block comments do not nest; remove the inner '/*'")
			return
		}

		if b == 13 and self.peek_at(self.pos + 1) != 10 {
			self.fail(COMMENT_CR)
			return
		}

		if b == 226 and is_bidi_control(self.bytes, self.pos) {
			self.fail(COMMENT_BIDI)
			return
		}

		void self.advance()
	}

	if not closed {
		self.fail_at(open_off, "unterminated block comment; close it with '*/'")
		return
	}

	while (
		self.pos < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) == 32
	) {
		void self.advance()
	}

	if (
		self.pos < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) == 47
		and self.peek_at(self.pos + 1) == 47
	) {
		self.skip_line_comment()
		return
	}

	if (
		self.pos < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) != 10
		and not (
			self.bytes.get(self.pos.to_uint64_wrapping()) == 13
			and self.peek_at(self.pos + 1) == 10
		)
	) {
		self.fail(
			"code cannot follow a block comment on the same line; start a new line"
		)
	}
}

fn var Lexer.scan_escape(interpolating Bool) Bool {
	n := self.bytes.length()
	backslash_off := self.pos - 1

	if self.pos >= n.to_int_wrapping() {
		self.fail(
			"unterminated text escape; a backslash needs a following character, e.g. \\n",
			code: "MS1001",
		)
		return false
	}

	c := self.advance()

	if c == 117 {
		if self.pos >= n.to_int_wrapping() {
			self.fail(
				"Unicode escapes use \\u{H}; write 1 to 6 hexadecimal digits in braces, e.g. \\u{1F600}",
				code: "MS1001",
			)
			return false
		}

		brace := self.advance()

		if brace != 123 {
			var err_off = self.pos
			if brace >= 128 { err_off = self.pos - 1 }
			self.fail_at(
				err_off,
				"Unicode escapes use \\u{H}; write 1 to 6 hexadecimal digits in braces, e.g. \\u{1F600}",
				code: "MS1001",
			)
			return false
		}

		start := self.pos
		var val = 0
		var overflow = false

		while (
			self.pos < n.to_int_wrapping()
			and self.bytes.get(self.pos.to_uint64_wrapping()) != 125
		) {
			ch := self.advance()
			d := hex_digit_value(ch)

			if d < 0 {
				var err_off = self.pos
				if ch >= 128 { err_off = self.pos - 1 }
				self.fail_at(
					err_off,
					"invalid Unicode scalar escape; use only hexadecimal digits 0-9 and a-f inside \\u{...}",
					code: "MS1001",
				)
				return false
			}

			if val > 1114111 {
				overflow = true
			} else {
				val = val * 16 + d
			}
		}

		digits := self.pos - start

		if (
			self.pos >= n.to_int_wrapping() or digits < 1 or digits > 6 or overflow
			or val > 1114111 or (val >= 55296 and val <= 57343)
		) {
			self.fail(
				"invalid Unicode scalar escape; use 1 to 6 hexadecimal digits for a value up to 10FFFF that is not a surrogate (D800-DFFF)",
				code: "MS1001",
			)
			return false
		}

		void self.advance()
		return true
	}

	if not interpolating and (c == 123 or c == 125) {
		self.fail_at(backslash_off, TEXT_PLAIN_BRACE)
		return false
	}

	if not is_simple_escape(c) {
		var esc = ""

		if is_graphic(c) {
			ch := self.source.slice(
				(self.pos - 1).to_uint64_wrapping(), self.pos.to_uint64_wrapping()
			)
			esc = f" \\{ch}"
		} else {
			q := quote_rune_at(self.bytes, self.source, self.pos - 1)
			esc = f": a backslash followed by {q}"
		}

		braces := if interpolating { "\\{ \\} (f text only) " } else { "" }
		self.fail_at(
			backslash_off,
			f"unknown text escape{esc}; valid escapes are \\n \\t \\r \\\\ \\\" {braces}and \\u\{H\}",
			code: "MS1001",
		)
		return false
	}

	return true
}

fn is_blank_slice(bytes &Bytes, start, end Int) Bool {
	var i = start

	while i < end {
		b := bytes.get(i.to_uint64_wrapping())
		if b != 32 and b != 9 { return false }

		i += 1
	}

	return true
}

fn var Lexer.scan_interpolation(open_off Int) Bool {
	n := self.bytes.length()
	var depth = 1
	start := self.pos

	while self.pos < n.to_int_wrapping() {
		b := self.bytes.get(self.pos.to_uint64_wrapping())

		if (
			b == 10 or b == 13 or (b == 47 and self.peek_at(self.pos + 1) == 47)
			or (b == 47 and self.peek_at(self.pos + 1) == 42)
		) {
			self.fail_at(
				open_off,
				f"newlines and comments are not allowed inside interpolation; keep the expression on one line, or bind it to a name first and interpolate the name ({BRACE_HINT})",
			)
			return false
		}

		if b == 92 {
			self.fail_at(
				open_off,
				f"a backslash cannot appear in the interpolated expression ({BRACE_HINT})",
			)
			return false
		}

		if b == 34 {
			if not self.scan_single_string(false, open_off) { return false }

			continue
		}

		after_word := (
			self.pos > 0
			and is_ident_cont(self.bytes.get((self.pos - 1).to_uint64_wrapping()))
		)

		if b == 102 and self.peek_at(self.pos + 1) == 34 and not after_word {
			void self.advance()
			if not self.scan_single_string(true, open_off) { return false }

			continue
		}

		if (
			b == 114
			and self.peek_at(self.pos + 1) == 34
			and not (
				self.peek_at(self.pos + 2) == 34 and self.peek_at(self.pos + 3) == 34
			)
			and not after_word
		) {
			if not self.scan_raw_line() { return false }

			continue
		}

		void self.advance()
		if b == 123 { depth += 1 }

		if b == 125 {
			depth -= 1

			if depth == 0 {
				if is_blank_slice(self.bytes, start, self.pos - 1) {
					self.fail(
						"empty interpolation; put an expression between the braces, or write \\{ for a literal brace"
					)
					return false
				}

				return true
			}
		}
	}

	self.fail_at(
		open_off,
		f"unterminated interpolation; add the closing \} before the closing quote ({BRACE_HINT})",
	)
	return false
}

fn var Lexer.scan_single_string(interpolating Bool, outer_interp_off Int) Bool {
	n := self.bytes.length()
	opened := self.pos
	void self.advance()

	while self.pos < n.to_int_wrapping() {
		b := self.advance()
		if b == 34 { return true }

		if b == 10 {
			if outer_interp_off >= 0 {
				self.fail_at(
					outer_interp_off,
					f"unterminated interpolation; the quote after this '\{' opens a nested text that never closes ({BRACE_HINT})",
				)
				return false
			}

			self.fail_at(
				opened,
				"unterminated text literal; text must close with '\"' on the same line, so add the quote or write \\n for a line break",
				code: "MS1001",
			)
			return false
		}

		if b == 13 and self.peek_at(self.pos) == 10 {
			if outer_interp_off >= 0 {
				self.fail_at(
					outer_interp_off,
					f"unterminated interpolation; the quote after this '\{' opens a nested text that never closes ({BRACE_HINT})",
				)
				return false
			}

			self.fail_at(
				opened,
				"unterminated text literal; text must close with '\"' on the same line, so add the quote or write \\n for a line break",
				code: "MS1001",
			)
			return false
		}

		if b < 32 {
			self.fail(
				"literal control characters are not allowed in text; write an escape such as \\t, \\r, or \\u{H}",
				code: "MS1001",
			)
			return false
		}

		if b == 226 and is_bidi_control(self.bytes, self.pos - 1) {
			self.fail_at(self.pos - 1, TEXT_BIDI)
			return false
		}

		if b == 92 {
			if not self.scan_escape(interpolating) { return false }
		} else if interpolating and b == 123 {
			if not self.scan_interpolation(self.pos - 1) { return false }
		} else if interpolating and b == 125 {
			self.fail(TEXT_UNMATCHED_BRACE)
			return false
		}
	}

	self.fail_at(
		opened, "unterminated text literal; add the closing '\"' on the same line",
		code: "MS1001"
	)
	return false
}

fn var Lexer.scan_raw_line() Bool {
	n := self.bytes.length()
	opened := self.pos
	void self.advance()
	void self.advance()

	while self.pos < n.to_int_wrapping() {
		b := self.advance()
		if b == 34 { return true }

		if b == 10 or (b == 13 and self.peek_at(self.pos) == 10) {
			self.fail_at(
				opened,
				"unterminated raw text literal; r\"...\" must close on the same line and cannot hold a quote, so add the quote or use r\"\"\" multi-line raw text",
				code: "MS1001",
			)
			return false
		}

		if b < 32 {
			self.fail(
				"literal control characters are not allowed in text; use r\"\"\" raw text for tabs, or write an escape such as \\t in non-raw text",
				code: "MS1001",
			)
			return false
		}

		if b == 226 and is_bidi_control(self.bytes, self.pos - 1) {
			self.fail_at(self.pos - 1, TEXT_BIDI)
			return false
		}
	}

	self.fail_at(
		opened, "unterminated raw text literal; add the closing '\"' on the same line",
		code: "MS1001"
	)
	return false
}

fn var Lexer.scan_multiline(raw, interpolating Bool) Bool {
	n := self.bytes.length()
	opened := self.pos
	prefix_len := if raw { 4 } else { 3 }
	for _k in 0..prefix_len { void self.advance() }
	if (
		self.pos < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) == 13
		and self.peek_at(self.pos + 1) == 10
	) {
		void self.advance()
	}

	if (
		self.pos >= n.to_int_wrapping()
		or self.bytes.get(self.pos.to_uint64_wrapping()) != 10
	) {
		self.fail_at(
			opened,
			"multi-line text must start on the line after its opening '\"\"\"'; add a line break after the opening quotes",
		)
		return false
	}

	var line_starts = List[Int]()
	var line_start = self.pos + 1

	while self.pos < n.to_int_wrapping() {
		b := self.advance()

		if b == 10 {
			line_start = self.pos
			line_starts.append(line_start)
		} else if (
			b == 34 and self.peek_at(self.pos) == 34
			and self.peek_at(self.pos + 1) == 34
		) {
			quote := self.pos - 1
			indent_len := quote - line_start

			if not is_blank_slice(self.bytes, line_start, quote) {
				self.fail_at(
					quote,
					"multi-line text closes with '\"\"\"' alone on its own line; move the closing quotes to a new line (a '\"\"\"' inside the text is not allowed, so write \\\" for a quote in non-raw text)",
				)
				return false
			}

			for ls in line_starts {
				if ls >= quote { continue }

				var le = ls
				while (
					le < n.to_int_wrapping()
					and self.bytes.get(le.to_uint64_wrapping()) != 10
				) {
					le += 1
				}
				if le > ls and self.bytes.get((le - 1).to_uint64_wrapping()) == 13 {
					le -= 1
				}
				if is_blank_slice(self.bytes, ls, le) { continue }

				var has_prefix = le - ls >= indent_len

				if has_prefix {
					var k = 0

					while k < indent_len {
						if (
							self.bytes.get(
								(
									ls + k
								).to_uint64_wrapping()
							) != self.bytes.get((line_start + k).to_uint64_wrapping())
						) {
							has_prefix = false
							break
						}

						k += 1
					}
				}

				if not has_prefix {
					self.fail_at(
						ls,
						"text line is indented less than the closing '\"\"\"'; indent it to the closing quotes' column, or move the closing quotes left",
						code: "MS1002",
					)
					return false
				}
			}

			void self.advance()
			void self.advance()
			return true
		} else if b == 13 and self.peek_at(self.pos) == 10 {
			continue
		} else if b < 32 and b != 9 {
			self.fail(
				"literal control characters are not allowed in text; write an escape such as \\t, \\r, or \\u{H}",
				code: "MS1001",
			)
			return false
		} else if b == 226 and is_bidi_control(self.bytes, self.pos - 1) {
			self.fail_at(self.pos - 1, TEXT_BIDI)
			return false
		} else if raw {
			continue
		} else if b == 92 {
			if not self.scan_escape(interpolating) { return false }
		} else if interpolating and b == 123 {
			if not self.scan_interpolation(self.pos - 1) { return false }
		} else if interpolating and b == 125 {
			self.fail(TEXT_UNMATCHED_BRACE)
			return false
		}
	}

	self.open_at_end = true
	self.fail_at(
		opened,
		"unterminated multi-line text; close it with '\"\"\"' alone on its own line"
	)
	return false
}

fn var Lexer.scan_digits(radix Int, after_digit_init Bool) Bool {
	n := self.bytes.length()
	var after_digit = after_digit_init

	while self.pos < n.to_int_wrapping() {
		b := self.bytes.get(self.pos.to_uint64_wrapping())
		ok := (
			(radix == 10 and is_digit(b)) or (radix == 16 and is_hex_digit(b))
			or (radix == 2 and is_binary_digit(b))
		)

		if ok {
			after_digit = true
		} else if b == 95 {
			nb := self.peek_at(self.pos + 1)
			next_ok := (
				self.pos + 1 < n.to_int_wrapping()
				and (
					(radix == 10 and is_digit(nb)) or (radix == 16 and is_hex_digit(nb))
					or (radix == 2 and is_binary_digit(nb))
				)
			)

			if not after_digit or not next_ok {
				self.fail(
					"a digit separator goes between two digits; write e.g. 1_000_000 or 0xFF_FF"
				)
				return false
			}

			after_digit = false
		} else {
			break
		}

		void self.advance()
	}

	return true
}

fn var Lexer.fail_number_suffix(start Int) Void {
	n := self.bytes.length()
	while (
		self.pos < n.to_int_wrapping()
		and is_ident_cont(self.bytes.get(self.pos.to_uint64_wrapping()))
	) {
		void self.advance()
	}

	word := self.source.slice(start.to_uint64_wrapping(), self.pos.to_uint64_wrapping())

	if word.starts_with("0X") or word.starts_with("0B") {
		low := if word.starts_with("0B") { "b" } else { "x" }
		rest := word.slice(2, word.length())
		self.fail_range(
			start, self.pos,
			f"invalid number {word}; the prefix is lowercase, so write 0{low}{rest}"
		)
		return
	}

	var reason = "the only numeric suffix is d for Decimal (1.5d), so put a space or operator after the number"

	if word.starts_with("0o") or word.starts_with("0O") {
		reason = "octal literals do not exist, so write the value in decimal, hexadecimal (0x) or binary (0b)"
	} else if word.contains("_") {
		reason = "a digit separator goes between two digits of the integer or fraction part, e.g. 1_000_000"
	}

	self.fail_range(start, self.pos, f"invalid number {word}; {reason}")
}

fn var Lexer.scan_number() Void {
	n := self.bytes.length()
	start := self.pos
	first := self.advance()
	zero := first == 48 and self.pos < n.to_int_wrapping()

	if (
		zero
		and (
			self.bytes.get(self.pos.to_uint64_wrapping()) == 120
			or self.bytes.get(self.pos.to_uint64_wrapping()) == 98
		)
	) {
		radix := if self.bytes.get(
			self.pos.to_uint64_wrapping()
		) == 98 { 2 } else { 16 }
		void self.advance()

		nb := self.peek_at(self.pos)
		first_ok := (
			self.pos < n.to_int_wrapping()
			and (
				(radix == 16 and is_hex_digit(nb))
				or (radix == 2 and is_binary_digit(nb))
			)
		)

		if not first_ok {
			self.fail(
				"a hexadecimal or binary literal requires digits after the prefix; write e.g. 0xFF or 0b1010",
				code: "MS1001",
			)
			return
		}

		if not self.scan_digits(radix, false) { return }

		if (
			self.pos < n.to_int_wrapping()
			and is_ident_cont(self.bytes.get(self.pos.to_uint64_wrapping()))
		) {
			self.fail(
				"invalid digit in a hexadecimal or binary literal; 0x takes 0-9 and a-f, 0b takes 0 and 1",
				code: "MS1001",
			)
			return
		}

		self.tokens.push(TK_INT, start.to_uint32() or 0, self.pos.to_uint32() or 0)
		return
	}

	if (
		zero
		and (
			is_digit(self.bytes.get(self.pos.to_uint64_wrapping()))
			or self.bytes.get(self.pos.to_uint64_wrapping()) == 95
		)
	) {
		self.fail(
			"leading zeros are not allowed in numeric literals; write the number without them, e.g. 42 instead of 042",
			code: "MS1001",
		)
		return
	}

	if not self.scan_digits(10, true) { return }

	var is_float = false

	if (
		self.pos + 1 < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) == 46
		and is_digit(self.bytes.get((self.pos + 1).to_uint64_wrapping()))
	) {
		is_float = true
		void self.advance()
		if not self.scan_digits(10, false) { return }
	}

	if (
		self.pos < n.to_int_wrapping()
		and (
			self.bytes.get(self.pos.to_uint64_wrapping()) == 101
			or self.bytes.get(self.pos.to_uint64_wrapping()) == 69
		)
	) {
		is_float = true
		void self.advance()
		if (
			self.pos < n.to_int_wrapping()
			and (
				self.bytes.get(self.pos.to_uint64_wrapping()) == 43
				or self.bytes.get(self.pos.to_uint64_wrapping()) == 45
			)
		) {
			void self.advance()
		}

		if (
			self.pos >= n.to_int_wrapping()
			or not is_digit(self.bytes.get(self.pos.to_uint64_wrapping()))
		) {
			self.fail("an exponent requires digits; write e.g. 1e3 or 2.5e-4")
			return
		}

		while (
			self.pos < n.to_int_wrapping()
			and is_digit(self.bytes.get(self.pos.to_uint64_wrapping()))
		) {
			void self.advance()
		}
	}

	if (
		self.pos < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) == 100
	) {
		is_float = true
		void self.advance()
	}

	if (
		self.pos < n.to_int_wrapping()
		and is_ident_start(self.bytes.get(self.pos.to_uint64_wrapping()))
	) {
		self.fail_number_suffix(start)
		return
	}

	var kind = TK_INT
	if is_float { kind = TK_FLOAT }
	self.tokens.push(kind, start.to_uint32() or 0, self.pos.to_uint32() or 0)
}

// The depth of the innermost open delimiter that closer `b` closes, or -1.
fn Lexer.opener_index_of(b UInt8) Int {
	var j = self.delims.length().to_int_wrapping() - 1

	while j >= 0 {
		if lex_closer_of(self.delims[j]) == b { return j }

		j -= 1
	}

	return -1
}

fn starts_declaration(kind UInt8) Bool {
	return (
		kind == TK_FN or kind == TK_TYPE or kind == TK_ENUM or kind == TK_INTERFACE
		or kind == TK_IMPORT or kind == TK_EXPORT or kind == TK_EXTERN
		or kind == TK_TEST
	)
}

// A declaration begins at the margin while brackets are still open: they are never
// closed, so they are reported at the end of the file, and the declaration starts
// afresh. The invalid token tells the parser the broken declaration ended here.
fn var Lexer.cut_off_delimiters(at Int) Void {
	top := self.delims.length().to_int_wrapping() - 1

	if not self.has_lost {
		self.has_lost = true
		self.lost_open = self.delims[top]
		self.lost_line = self.delim_lines[top]
		self.lost_col = self.delim_cols[top]
	}

	self.delims.clear()
	self.delim_lines.clear()
	self.delim_cols.clear()
	self.tokens.push(TK_INVALID, at.to_uint32() or 0, at.to_uint32() or 0)
}

// Ends a failed token. It becomes one invalid token; the diagnostic is already
// recorded. A single character the lexer refused (a stray symbol, a bad closing
// bracket) is just stepped over. A token that failed partway (a text, a number) skips
// the rest of its line, and the brackets in the skipped part still open and close, so
// one bad line does not unbalance the lines after it.
fn var Lexer.resync(token_start Int) Void {
	n := self.bytes.length()
	lo := token_start.to_uint32() or 0
	self.failed = false

	// A closing bracket that matches an outer opener closes it, as a token; the loop
	// below consumes it.
	repairs := (
		self.pos <= token_start
		and self.opener_index_of(self.bytes.get(token_start.to_uint64_wrapping())) >= 0
	)

	if not repairs {
		end := if self.pos > token_start { self.pos } else { token_start + 1 }
		self.tokens.push(TK_INVALID, lo, end.to_uint32() or 0)
		if self.pos <= token_start { void self.advance() }
	}

	var in_comment = false

	// What the rest of the line opens and closes among itself is left out, as C leaves
	// a line that fails to lex out of its delimiter count; only a closer that matches
	// an opener of an earlier line closes it.
	var local = 0

	while (
		self.pos < n.to_int_wrapping()
		and self.bytes.get(self.pos.to_uint64_wrapping()) != 10
	) {
		b := self.bytes.get(self.pos.to_uint64_wrapping())
		if b == 47 and self.peek_at(self.pos + 1) == 47 { in_comment = true }

		if not in_comment {
			at := self.pos.to_uint32() or 0
			closes := self.opener_index_of(b)

			if b == 40 or b == 91 or b == 123 {
				local += 1
			} else if closes >= 0 and local > 0 {
				local -= 1
			} else if closes >= 0 {
				while self.delims.length().to_int_wrapping() > closes {
					void self.delims.pop()
					void self.delim_lines.pop()
					void self.delim_cols.pop()
				}

				self.tokens.push(single_byte_kind(b), at, at + 1)
			}
		}

		void self.advance()
	}
}

type LexRunResult {
	tokens TokenList
	diags List[Diagnostic]
	open_at_end Bool
}

export fn lex(file UInt32, source &String) LexResult {
	r := lex_run(file, source, 1, false, false)
	return LexResult(r.tokens.clone(), r.diags.clone())
}

export fn lex_strict(file UInt32, source &String, base_line Int) LexResult {
	r := lex_run(file, source, base_line, true, false)
	return LexResult(r.tokens.clone(), r.diags.clone())
}

export fn lex_ends_open(source &String) Bool {
	r := lex_run(0, source, 1, false, true)
	return r.open_at_end
}

// Whether `source` cannot be lexed at all: it starts with a byte-order mark or is not
// UTF-8. Its one diagnostic is the whole story; recovering past it only adds noise.
export fn unlexable_source(source &String) Bool {
	bytes := source.view_bytes()
	return (
		(
			bytes.length() >= 3 and bytes.get(0) == 239 and bytes.get(1) == 187
			and bytes.get(2) == 191
		)
		or utf8_invalid_at(bytes) < bytes.length().to_int_wrapping()
	)
}

fn lex_run(
	file UInt32, source &String, base_line Int, strict, tolerant Bool
) LexRunResult {
	bytes := source.view_bytes()
	n := bytes.length()
	var lx = Lexer(
		file: file, source: source.clone(), bytes: bytes.clone(), pos: 0,
		line: base_line, col: 1, at_line_start: true, tokens: token_list_new(),
		diags: [], delims: [], delim_lines: [], delim_cols: [], has_lost: false,
		lost_open: 0, lost_line: 0, lost_col: 0, failed: false, open_at_end: false
	)

	if (
		n >= 3 and lx.bytes.get(0) == 239 and lx.bytes.get(1) == 187
		and lx.bytes.get(2) == 191
	) {
		lx.fail_at(
			0, "a byte-order mark is not allowed; save the file as UTF-8 without BOM"
		)
		return LexRunResult(lx.tokens.clone(), lx.diags.clone(), false)
	}

	bad_utf8 := utf8_invalid_at(lx.bytes)

	if bad_utf8 < n.to_int_wrapping() {
		lx.fail_at(bad_utf8, INVALID_UTF8)
		return LexRunResult(lx.tokens.clone(), lx.diags.clone(), false)
	}

	var token_start = 0
	var line_delim_depth = 0

	while lx.pos < n.to_int_wrapping() {
		if lx.failed {
			if strict { break }

			if tolerant {
				if lx.open_at_end { break }

				while lx.delims.length().to_int_wrapping() > line_delim_depth {
					void lx.delims.pop()
					void lx.delim_lines.pop()
					void lx.delim_cols.pop()
				}

				while (
					lx.pos < n.to_int_wrapping()
					and lx.bytes.get(lx.pos.to_uint64_wrapping()) != 10
				) {
					void lx.advance()
				}
				if lx.pos < n.to_int_wrapping() { void lx.advance() }
				lx.failed = false
				continue
			}

			lx.resync(token_start)
			continue
		}

		if tolerant and lx.at_line_start {
			line_delim_depth = lx.delims.length().to_int_wrapping()
		}
		token_start = lx.pos

		b := lx.bytes.get(lx.pos.to_uint64_wrapping())

		if b == 32 {
			var end = lx.pos + 1
			while (
				end < n.to_int_wrapping()
				and lx.bytes.get(end.to_uint64_wrapping()) == 32
			) {
				end += 1
			}
			lx.skip_plain(end)
			continue
		}

		if b == 9 {
			if lx.at_line_start {
				void lx.advance()
				continue
			}

			lx.fail(
				"tabs are allowed only in indentation, and lone carriage returns not at all; use spaces between tokens, and line endings of LF or CRLF"
			)
			continue
		}

		if b == 13 {
			if lx.peek_at(lx.pos + 1) == 10 {
				void lx.advance()
				continue
			}

			lx.fail(
				"tabs are allowed only in indentation, and lone carriage returns not at all; use spaces between tokens, and line endings of LF or CRLF"
			)
			continue
		}

		if b == 10 {
			lo := lx.pos.to_uint32() or 0
			void lx.advance()
			lx.tokens.push(TK_NEWLINE, lo, lo)
			continue
		}

		// Line comment //
		if b == 47 and lx.peek_at(lx.pos + 1) == 47 {
			void lx.advance()
			void lx.advance()
			lx.skip_line_comment()
			continue
		}

		// Block comment /* ... */
		if b == 47 and lx.peek_at(lx.pos + 1) == 42 {
			lx.skip_block_comment()
			continue
		}

		// Prefixed strings: f"...", r"...", f"""...""", r"""..."""
		if (b == 102 or b == 114) and lx.peek_at(lx.pos + 1) == 34 {
			start := lx.pos
			raw := b == 114
			triple := lx.peek_at(lx.pos + 2) == 34 and lx.peek_at(lx.pos + 3) == 34

			if raw {
				if triple {
					if not lx.scan_multiline(true, false) {
						if strict or lx.open_at_end { break }

						continue
					}
				} else {
					if not lx.scan_raw_line() {
						if strict { break }

						continue
					}
				}

				lx.tokens.push(
					TK_RSTRING, start.to_uint32() or 0, lx.pos.to_uint32() or 0
				)
			} else {
				void lx.advance()

				if triple {
					if not lx.scan_multiline(false, true) {
						if strict or lx.open_at_end { break }

						continue
					}
				} else {
					if not lx.scan_single_string(true, -1) {
						if strict { break }

						continue
					}
				}

				lx.tokens.push(
					TK_FSTRING, start.to_uint32() or 0, lx.pos.to_uint32() or 0
				)
			}

			continue
		}

		// Plain single or triple string literal
		if b == 34 {
			start := lx.pos
			triple := lx.peek_at(lx.pos + 1) == 34 and lx.peek_at(lx.pos + 2) == 34

			if triple {
				if not lx.scan_multiline(false, false) {
					if strict or lx.open_at_end { break }

					continue
				}
			} else {
				if not lx.scan_single_string(false, -1) {
					if strict { break }

					continue
				}
			}

			lx.tokens.push(TK_STRING, start.to_uint32() or 0, lx.pos.to_uint32() or 0)
			continue
		}

		// Identifier or keyword (ASCII only)
		if is_ident_start(b) {
			start := lx.pos
			var end = start + 1
			while (
				end < n.to_int_wrapping()
				and is_ident_cont(lx.bytes.get(end.to_uint64_wrapping()))
			) {
				end += 1
			}

			at_margin := lx.col == 1
			lx.at_line_start = false
			lx.skip_plain(end)

			word := source.view(start.to_uint64_wrapping(), lx.pos.to_uint64_wrapping())
			kind := keyword_kind(word)
			if (
				not strict and not tolerant and at_margin and starts_declaration(kind)
				and not lx.delims.is_empty()
			) {
				lx.cut_off_delimiters(start)
			}
			lx.tokens.push(kind, start.to_uint32() or 0, lx.pos.to_uint32() or 0)
			continue
		}

		// Number literal
		if is_digit(b) {
			lx.scan_number()
			continue
		}

		// Three-character operator: ...
		next := lx.peek_at(lx.pos + 1)
		start_u := lx.pos.to_uint32() or 0

		if b == 46 and next == 46 and lx.peek_at(lx.pos + 2) == 46 {
			void lx.advance()
			void lx.advance()
			void lx.advance()
			lx.tokens.push(TK_ELLIPSIS, start_u, lx.pos.to_uint32() or 0)
			continue
		}

		// Shifts and the operator-and-`=` forms of the bitwise operators
		after := lx.peek_at(lx.pos + 2)
		wide := bit_operator_kind(b, next, after, lx.peek_at(lx.pos + 3))

		if wide != TK_INVALID {
			for step in 0..bit_operator_length(wide) {
				void lx.advance()
			}
			lx.tokens.push(wide, start_u, lx.pos.to_uint32() or 0)
			continue
		}

		// Two-character operators
		two_kind := two_byte_kind(b, next)

		if two_kind != TK_INVALID {
			void lx.advance()
			void lx.advance()
			lx.tokens.push(two_kind, start_u, lx.pos.to_uint32() or 0)
			continue
		}

		// Single-character punctuation & operators
		var kind = single_byte_kind(b)
		if b == 33 and lx.bang_is_result_suffix() { kind = TK_BANG }

		if kind == TK_INVALID {
			lx.fail_unexpected_char(b)
			continue
		}

		if b == 40 or b == 91 or b == 123 {
			lx.open_delim(b)
		} else if b == 41 or b == 93 or b == 125 {
			if not lx.close_delim(b) { continue }
		}

		void lx.advance()
		lx.tokens.push(kind, start_u, lx.pos.to_uint32() or 0)
	}

	if lx.failed and not strict { lx.resync(token_start) }

	if not lx.failed and (lx.has_lost or not lx.delims.is_empty()) {
		lx.open_at_end = true

		top := lx.delims.length().to_int_wrapping() - 1
		open := if lx.has_lost { lx.lost_open } else { lx.delims[top] }
		ol := if lx.has_lost { lx.lost_line } else { lx.delim_lines[top] }
		oc := if lx.has_lost { lx.lost_col } else { lx.delim_cols[top] }
		och := ascii_char(open)
		ech := ascii_char(lex_closer_of(open))
		lx.fail(
			f"unterminated delimiter '{och}' opened at line {ol}:{oc}; add the matching '{ech}' before the end of the file"
		)

		// The parser reaching the end of the file has the same mistake to report.
		lx.tokens.push(TK_INVALID, n.to_uint32() or 0, n.to_uint32() or 0)
	}

	eof := n.to_uint32() or 0
	lx.tokens.push(TK_EOF, eof, eof)
	return LexRunResult(lx.tokens.clone(), lx.diags.clone(), lx.open_at_end)
}

fn cont_starts_with(bytes &Bytes, at Int, needle &String) Bool {
	nb := needle.view_bytes()
	if at + nb.length().to_int_wrapping() > bytes.length().to_int_wrapping() {
		return false
	}

	for i in 0..nb.length().to_int_wrapping() {
		if bytes.get((at + i).to_uint64_wrapping()) != nb.get(i.to_uint64_wrapping()) {
			return false
		}
	}
	return true
}

fn cont_prefixes_text(bytes &Bytes, at Int, prefix &String) Bool {
	if not cont_starts_with(bytes, at, prefix) { return false }
	return at == 0 or not is_ident_cont(bytes.get((at - 1).to_uint64_wrapping()))
}

// Which physical lines lie inside a multi-line comment or text literal that began on an
// earlier line (port of src/compiler/syntax/lex_continue.c ms_lex_continuations).
export fn lex_continuations(source &String, roots &List[Bool]) List[Bool] {
	bytes := source.view_bytes()
	n := bytes.length()
	var count = 1
	for i in 0..n {
		if bytes.get(i) == 10 { count += 1 }
	}

	var lines = (0..count).map(_i => false)
	var pos = 0
	var line = 1
	var col = 1
	var depth = 0
	var invalid_text_header = false
	var leading_line = 0
	var first_token = 0

	while pos < n.to_int_wrapping() {
		first := line - 1
		if col == 1 and first < roots.length().to_int_wrapping() and roots[first] {
			depth = 0
		}

		b := bytes.get(pos.to_uint64_wrapping())

		if (
			b == 47 and pos + 1 < n.to_int_wrapping()
			and bytes.get((pos + 1).to_uint64_wrapping()) == 47
		) {
			while (
				pos < n.to_int_wrapping() and bytes.get(pos.to_uint64_wrapping()) != 10
			) {
				pos += 1
				col += 1
			}
		} else if (
			b == 47 and pos + 1 < n.to_int_wrapping()
			and bytes.get((pos + 1).to_uint64_wrapping()) == 42
		) {
			pos += 2
			col += 2

			while pos < n.to_int_wrapping() {
				if (
					pos + 1 < n.to_int_wrapping()
					and bytes.get(pos.to_uint64_wrapping()) == 42
					and bytes.get((pos + 1).to_uint64_wrapping()) == 47
				) {
					pos += 2
					col += 2
					break
				}

				c := bytes.get(pos.to_uint64_wrapping())
				pos += 1

				if c == 10 {
					line += 1
					col = 1
				} else {
					col += 1
				}
			}
		} else if cont_prefixes_text(bytes, pos, "f\"") {
			pos += 1
			col += 1
		} else if (
			cont_prefixes_text(bytes, pos, "r\"")
			and not cont_starts_with(bytes, pos + 2, "\"\"")
		) {
			pos += 2
			col += 2

			while pos < n.to_int_wrapping() {
				c := bytes.get(pos.to_uint64_wrapping())
				pos += 1

				if c == 10 {
					line += 1
					col = 1
					break
				}

				col += 1
				if c == 34 { break }
			}
		} else if (
			cont_starts_with(bytes, pos, "r\"\"\"")
			or cont_starts_with(bytes, pos, "\"\"\"")
		) {
			raw := b == 114

			if leading_line != line {
				leading_line = line

				line_start := pos - (col - 1)
				var at = if line_start < 0 { 0 } else { line_start }
				while (
					at < n.to_int_wrapping()
					and (
						bytes.get(at.to_uint64_wrapping()) == 32
						or bytes.get(at.to_uint64_wrapping()) == 9
					)
				) {
					at += 1
				}
				first_token = at
			}

			standalone := pos == first_token
			step := if raw { 4 } else { 3 }
			pos += step
			col += step

			body := (
				pos < n.to_int_wrapping()
				and (
					bytes.get(pos.to_uint64_wrapping()) == 10
					or (
						bytes.get(pos.to_uint64_wrapping()) == 13
						and pos + 1 < n.to_int_wrapping()
						and bytes.get((pos + 1).to_uint64_wrapping()) == 10
					)
				)
			)
			closing_invalid := (
				invalid_text_header and standalone and not raw and depth == 0
			)
			invalid_text_header = not body

			if body and not closing_invalid {
				while pos < n.to_int_wrapping() {
					if cont_starts_with(bytes, pos, "\"\"\"") {
						pos += 3
						col += 3
						break
					}

					c := bytes.get(pos.to_uint64_wrapping())
					pos += 1

					if c == 10 {
						line += 1
						col = 1
					} else {
						col += 1
					}

					if not raw and c == 92 and pos < n.to_int_wrapping() {
						c2 := bytes.get(pos.to_uint64_wrapping())
						pos += 1

						if c2 == 10 {
							line += 1
							col = 1
						} else {
							col += 1
						}
					}
				}
			}
		} else if b == 34 {
			pos += 1
			col += 1

			while pos < n.to_int_wrapping() {
				c := bytes.get(pos.to_uint64_wrapping())
				pos += 1

				if c == 10 {
					line += 1
					col = 1
					break
				}

				col += 1
				if c == 34 { break }

				if c == 92 and pos < n.to_int_wrapping() {
					c2 := bytes.get(pos.to_uint64_wrapping())
					pos += 1

					if c2 == 10 {
						line += 1
						col = 1
						break
					}

					col += 1
				}
			}
		} else {
			pos += 1

			if b == 10 {
				line += 1
				col = 1
			} else {
				col += 1

				if b == 40 or b == 91 or b == 123 {
					depth += 1
				} else if (b == 41 or b == 93 or b == 125) and depth > 0 {
					depth -= 1
				}
			}
		}

		last := line - 1 - (if col == 1 { 1 } else { 0 })
		var ln = first + 1

		while ln <= last and ln < count {
			lines[ln.to_uint64_wrapping()] = true
			ln += 1
		}
	}

	return lines
}

// The shift or bitwise operator-and-`=` token that starts with these four bytes, or `TK_INVALID`.
fn bit_operator_kind(b, c1, c2, c3 UInt8) UInt8 {
	if b == 62 and c1 == 62 and c2 == 62 {
		return if c3 == 61 { TK_USHR_EQ } else { TK_USHR }
	}
	if b == 60 and c1 == 60 { return if c2 == 61 { TK_SHL_EQ } else { TK_SHL } }
	if b == 62 and c1 == 62 { return if c2 == 61 { TK_SHR_EQ } else { TK_SHR } }
	if c1 == 61 and b == 38 { return TK_AMP_EQ }
	if c1 == 61 and b == 124 { return TK_PIPE_EQ }
	if c1 == 61 and b == 94 { return TK_CARET_EQ }

	return TK_INVALID
}

// How many bytes the token from `bit_operator_kind` spans.
fn bit_operator_length(kind UInt8) Int {
	if kind == TK_USHR_EQ { return 4 }
	if kind == TK_USHR or kind == TK_SHL_EQ or kind == TK_SHR_EQ { return 3 }

	return 2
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
	if b == 38 { return TK_AMP }
	if b == 124 { return TK_PIPE }
	if b == 94 { return TK_CARET }
	if b == 126 { return TK_TILDE }

	return TK_INVALID
}
