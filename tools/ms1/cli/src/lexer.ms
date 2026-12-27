// Full Manuscript lexer using TextScanner and match byte ranges.
import (
	TextScanner from "@std/text/scanner.ms",

	DiagBag, Span from "./diag.ms",
)

export enum TokKind {
	Eof
	Newline
	Name
	Number
	ByteLit
	StringLit
	RawStringLit
	FStringLit
	// Keywords
	KwAnd
	KwBreak
	KwContinue
	KwElse
	KwEnum
	KwExport
	KwExtern
	KwFalse
	KwFixture
	KwFn
	KwFor
	KwIf
	KwImport
	KwIn
	KwInterface
	KwMatch
	KwNot
	KwOr
	KwReturn
	KwSelf
	KwTest
	KwTrue
	KwType
	KwVoid
	KwVar
	KwWhile
	Underscore
	// Delimiters & punctuation
	LParen
	RParen
	LBracket
	RBracket
	LBrace
	RBrace
	Colon
	Comma
	Dot
	Question
	Bang
	// Operators
	Plus
	Minus
	Star
	Slash
	Percent
	Lt
	Gt
	Assign
	Amp
	Pipe
	Caret
	Tilde
	Ellipsis
	DotDotEq
	DotDot
	ColonAssign
	Arrow
	FatArrow
	EqEq
	NotEq
	Le
	Ge
	Shl
	Shr
	Ushr
	PlusEq
	MinusEq
	StarEq
	SlashEq
	PercentEq
	AmpEq
	PipeEq
	CaretEq
	ShlEq
	ShrEq
	UshrEq
}

export type Token {
	kind TokKind
	text String
	span Span
}

export fn tok_is_contextual(kind TokKind) Bool {
	return match kind {
		KwBreak | KwContinue | KwEnum | KwExport | KwExtern | KwFixture | KwFor | KwIf |
		KwImport | KwIn | KwInterface | KwMatch | KwReturn | KwTest | KwType |
		KwWhile => true
		_ => false
	}
}

fn keyword_kind(word &String) TokKind {
	return match word {
		"and" => TokKind.KwAnd
		"break" => TokKind.KwBreak
		"continue" => TokKind.KwContinue
		"else" => TokKind.KwElse
		"enum" => TokKind.KwEnum
		"export" => TokKind.KwExport
		"extern" => TokKind.KwExtern
		"false" => TokKind.KwFalse
		"fixture" => TokKind.KwFixture
		"fn" => TokKind.KwFn
		"for" => TokKind.KwFor
		"if" => TokKind.KwIf
		"import" => TokKind.KwImport
		"in" => TokKind.KwIn
		"interface" => TokKind.KwInterface
		"match" => TokKind.KwMatch
		"not" => TokKind.KwNot
		"or" => TokKind.KwOr
		"return" => TokKind.KwReturn
		"self" => TokKind.KwSelf
		"test" => TokKind.KwTest
		"true" => TokKind.KwTrue
		"type" => TokKind.KwType
		"void" => TokKind.KwVoid
		"var" => TokKind.KwVar
		"while" => TokKind.KwWhile
		"_" => TokKind.Underscore
		_ => TokKind.Name
	}
}

fn is_ident_start(b UInt8) Bool {
	return match b {
		b'a'..=b'z' | b'A'..=b'Z' | b'_' => true
		_ => b >= 128
	}
}

fn is_ident_cont(b UInt8) Bool {
	return match b {
		b'a'..=b'z' | b'A'..=b'Z' | b'0'..=b'9' | b'_' => true
		_ => b >= 128
	}
}

fn is_hex_digit(b UInt8) Bool {
	return match b {
		b'0'..=b'9' | b'a'..=b'f' | b'A'..=b'F' => true
		_ => false
	}
}

type Lexer {
	file, src String
	pos UInt = 0
	line, col UInt = 1
	brace_depth, paren_depth, bracket_depth UInt = 0
}

fn Lexer.at_end() Bool => return self.pos >= self.src.length()

fn Lexer.peek(ahead UInt = 0) UInt8 {
	raw := self.src.view_bytes()
	idx := self.pos + ahead
	if idx >= raw.length() { return 0 }

	return raw[idx]
}

fn var Lexer.bump() UInt8 {
	raw := self.src.view_bytes()
	if self.pos >= raw.length() { return 0 }

	b := raw[self.pos]
	self.pos += 1

	if b == b'\n' {
		self.line += 1
		self.col = 1
	} else {
		self.col += 1
	}

	return b
}

fn Lexer.span_from(start_pos, start_line, start_col UInt) Span {
	return Span(
		file: self.file.clone(), offset: start_pos, end: self.pos, line: start_line,
		col: start_col
	)
}

fn var Lexer.skip_ws_and_comments(var diags &DiagBag) Bool {
	var saw_newline = false

	while not self.at_end() {
		b := self.peek()

		match b {
			b' ' | b'\t' | b'\r' => { void self.bump() }
			b'\n' => {
				void self.bump()
				saw_newline = true
			}
			b'/' => {
				next := self.peek(1)

				if next == b'/' {
					while not self.at_end() and self.peek() != b'\n' {
						void self.bump()
					}
				} else if next == b'*' {
					sl := self.line
					sc := self.col
					sp := self.pos
					void self.bump()
					void self.bump()

					var depth = 1

					while not self.at_end() and depth > 0 {
						if self.peek() == b'/' and self.peek(1) == b'*' {
							void self.bump()
							void self.bump()
							depth += 1
						} else if self.peek() == b'*' and self.peek(1) == b'/' {
							void self.bump()
							void self.bump()
							depth -= 1
						} else {
							if self.bump() == b'\n' { saw_newline = true }
						}
					}

					if depth > 0 {
						diags.parse_err(
							self.span_from(sp, sl, sc), "unterminated block comment"
						)
					}
				} else {
					break
				}
			}
			_ => break
		}
	}

	return saw_newline
}

fn var Lexer.scan_quoted(
	quote UInt8, raw_mode, fstring Bool, var diags &DiagBag
) String {
	sp := self.pos
	sl := self.line
	sc := self.col
	void self.bump()

	// Triple-quoted multiline string support
	if quote == b'"' and self.peek() == b'"' and self.peek(1) == b'"' {
		void self.bump()
		void self.bump()

		start := self.pos

		while not self.at_end() {
			if self.peek() == b'"' and self.peek(1) == b'"' and self.peek(2) == b'"' {
				text := self.src.slice(start, self.pos)
				void self.bump()
				void self.bump()
				void self.bump()
				return text
			}

			void self.bump()
		}

		diags.parse_err(self.span_from(sp, sl, sc), "unterminated triple-quoted string")
		return self.src.slice(start, self.pos)
	}

	start := self.pos
	var interp_depth = 0

	while not self.at_end() {
		b := self.peek()

		if b == b'\n' and not fstring {
			diags.parse_err(self.span_from(sp, sl, sc), "unterminated string literal")
			return self.src.slice(start, self.pos)
		}

		if not raw_mode and b == b'\\' {
			void self.bump()
			if not self.at_end() { void self.bump() }
			continue
		}

		if fstring {
			if b == b'{' {
				if self.peek(1) == b'{' {
					void self.bump()
					void self.bump()
					continue
				}

				interp_depth += 1
				void self.bump()
				continue
			}

			if b == b'}' {
				if interp_depth > 0 {
					interp_depth -= 1
					void self.bump()
					continue
				}

				if self.peek(1) == b'}' {
					void self.bump()
					void self.bump()
					continue
				}
			}

			if interp_depth > 0 and b == b'"' {
				// Nested string inside f-string interpolation
				void self.scan_quoted(b'"', false, false, diags)
				continue
			}
		}

		if b == quote and interp_depth == 0 {
			text := self.src.slice(start, self.pos)
			void self.bump()
			return text
		}

		void self.bump()
	}

	diags.parse_err(self.span_from(sp, sl, sc), "unterminated string literal")
	return self.src.slice(start, self.pos)
}

fn var Lexer.scan_number() String {
	start := self.pos

	if self.peek() == b'0' {
		match self.peek(1) {
			b'x' | b'X' => {
				void self.bump()
				void self.bump()
				while is_hex_digit(self.peek()) or self.peek() == b'_' {
					void self.bump()
				}
				return self.src.slice(start, self.pos)
			}
			b'b' | b'B' => {
				void self.bump()
				void self.bump()
				while self.peek() == b'0' or self.peek() == b'1' or self.peek() == b'_' {
					void self.bump()
				}
				return self.src.slice(start, self.pos)
			}
			b'o' | b'O' => {
				void self.bump()
				void self.bump()
				while (
					(self.peek() >= b'0' and self.peek() <= b'7') or self.peek() == b'_'
				) {
					void self.bump()
				}
				return self.src.slice(start, self.pos)
			}
			_ => void
		}
	}

	while (self.peek() >= b'0' and self.peek() <= b'9') or self.peek() == b'_' {
		void self.bump()
	}

	if self.peek() == b'.' and self.peek(1) >= b'0' and self.peek(1) <= b'9' {
		void self.bump()
		while (self.peek() >= b'0' and self.peek() <= b'9') or self.peek() == b'_' {
			void self.bump()
		}
	}

	if self.peek() == b'e' or self.peek() == b'E' {
		void self.bump()
		if self.peek() == b'+' or self.peek() == b'-' { void self.bump() }
		while (self.peek() >= b'0' and self.peek() <= b'9') or self.peek() == b'_' {
			void self.bump()
		}
	}

	return self.src.slice(start, self.pos)
}

fn var Lexer.eat_or(expect UInt8, hit, miss TokKind) TokKind {
	if self.peek() == expect {
		void self.bump()
		return hit
	}

	return miss
}

fn var Lexer.scan_punct(var diags &DiagBag) Token {
	sp := self.pos
	sl := self.line
	sc := self.col
	b0 := self.bump()
	b1 := self.peek()
	b2 := self.peek(1)

	kind := match b0 {
		b'(' => {
			self.paren_depth += 1
			TokKind.LParen
		}
		b')' => {
			if self.paren_depth > 0 { self.paren_depth -= 1 }
			TokKind.RParen
		}
		b'[' => {
			self.bracket_depth += 1
			TokKind.LBracket
		}
		b']' => {
			if self.bracket_depth > 0 { self.bracket_depth -= 1 }
			TokKind.RBracket
		}
		b'{' => TokKind.LBrace
		b'}' => TokKind.RBrace
		b',' => TokKind.Comma
		b'?' => TokKind.Question
		b'~' => TokKind.Tilde
		b':' => self.eat_or(b'=', TokKind.ColonAssign, TokKind.Colon)
		b'!' => self.eat_or(b'=', TokKind.NotEq, TokKind.Bang)
		b'+' => self.eat_or(b'=', TokKind.PlusEq, TokKind.Plus)
		b'*' => self.eat_or(b'=', TokKind.StarEq, TokKind.Star)
		b'/' => self.eat_or(b'=', TokKind.SlashEq, TokKind.Slash)
		b'%' => self.eat_or(b'=', TokKind.PercentEq, TokKind.Percent)
		b'&' => self.eat_or(b'=', TokKind.AmpEq, TokKind.Amp)
		b'|' => self.eat_or(b'=', TokKind.PipeEq, TokKind.Pipe)
		b'^' => self.eat_or(b'=', TokKind.CaretEq, TokKind.Caret)
		b'-' => {
			if b1 == b'>' {
				void self.bump()
				return Token(
					kind: TokKind.Arrow, text: "->", span: self.span_from(sp, sl, sc)
				)
			}
			self.eat_or(b'=', TokKind.MinusEq, TokKind.Minus)
		}
		b'=' => {
			if b1 == b'>' {
				void self.bump()
				return Token(
					kind: TokKind.FatArrow, text: "=>", span: self.span_from(sp, sl, sc)
				)
			}
			self.eat_or(b'=', TokKind.EqEq, TokKind.Assign)
		}
		b'.' => {
			if b1 == b'.' and b2 == b'.' {
				void self.bump()
				void self.bump()
				return Token(
					kind: TokKind.Ellipsis, text: "...",
					span: self.span_from(sp, sl, sc)
				)
			}

			if b1 == b'.' and b2 == b'=' {
				void self.bump()
				void self.bump()
				return Token(
					kind: TokKind.DotDotEq, text: "..=",
					span: self.span_from(sp, sl, sc)
				)
			}
			self.eat_or(b'.', TokKind.DotDot, TokKind.Dot)
		}
		b'<' => {
			if b1 == b'<' and b2 == b'=' {
				void self.bump()
				void self.bump()
				return Token(
					kind: TokKind.ShlEq, text: "<<=", span: self.span_from(sp, sl, sc)
				)
			}

			if b1 == b'<' {
				void self.bump()
				return Token(
					kind: TokKind.Shl, text: "<<", span: self.span_from(sp, sl, sc)
				)
			}
			self.eat_or(b'=', TokKind.Le, TokKind.Lt)
		}
		b'>' => {
			if b1 == b'>' and b2 == b'>' {
				void self.bump()
				void self.bump()

				k := self.eat_or(b'=', TokKind.UshrEq, TokKind.Ushr)
				return Token(
					kind: k, text: self.src.slice(sp, self.pos),
					span: self.span_from(sp, sl, sc)
				)
			}

			if b1 == b'>' and b2 == b'=' {
				void self.bump()
				void self.bump()
				return Token(
					kind: TokKind.ShrEq, text: ">>=", span: self.span_from(sp, sl, sc)
				)
			}

			if b1 == b'>' {
				void self.bump()
				return Token(
					kind: TokKind.Shr, text: ">>", span: self.span_from(sp, sl, sc)
				)
			}
			self.eat_or(b'=', TokKind.Ge, TokKind.Gt)
		}
		_ => {
			diags.parse_err(
				self.span_from(sp, sl, sc),
				f"unexpected character '{self.src.slice(sp, self.pos)}'"
			)
			TokKind.Name
		}
	}

	return Token(
		kind: kind, text: self.src.slice(sp, self.pos), span: self.span_from(sp, sl, sc)
	)
}

export fn lex(file, src &String, var diags &DiagBag) List[Token] {
	var lx = Lexer(file: file.clone(), src: src.clone())
	var out = List[Token](reserve: src.length() / 4 + 8)

	while true {
		saw_nl := lx.skip_ws_and_comments(diags)

		if (
			saw_nl and lx.paren_depth == 0 and lx.bracket_depth == 0
			and not out.is_empty()
		) {
			last := out[out.length() - 1].kind

			needs_nl := match last {
				Newline | LBrace | LParen | LBracket | Comma | Pipe => false
				_ => true
			}

			if needs_nl {
				out.append(Token(
					kind: TokKind.Newline,
					text: "\n",
					span: Span(
						file: file.clone(), offset: lx.pos, end: lx.pos, line: lx.line,
						col: lx.col
					),
				))
			}
		}

		if lx.at_end() { break }

		sp := lx.pos
		sl := lx.line
		sc := lx.col
		b := lx.peek()

		if b == b'b' and lx.peek(1) == b'\'' {
			void lx.bump()

			body := lx.scan_quoted(b'\'', false, false, diags)
			out.append(
				Token(
					kind: TokKind.ByteLit, text: body, span: lx.span_from(sp, sl, sc)
				)
			)
			continue
		}

		if b == b'f' and lx.peek(1) == b'"' {
			void lx.bump()

			body := lx.scan_quoted(b'"', false, true, diags)
			out.append(Token(
				kind: TokKind.FStringLit, text: body, span: lx.span_from(sp, sl, sc)
			))
			continue
		}

		if b == b'r' and lx.peek(1) == b'"' {
			void lx.bump()

			body := lx.scan_quoted(b'"', true, false, diags)
			out.append(Token(
				kind: TokKind.RawStringLit, text: body, span: lx.span_from(sp, sl, sc)
			))
			continue
		}

		if b == b'"' {
			body := lx.scan_quoted(b'"', false, false, diags)
			out.append(Token(
				kind: TokKind.StringLit, text: body, span: lx.span_from(sp, sl, sc)
			))
			continue
		}

		if b >= b'0' and b <= b'9' {
			num := lx.scan_number()
			out.append(
				Token(
					kind: TokKind.Number, text: num, span: lx.span_from(sp, sl, sc)
				)
			)
			continue
		}

		if is_ident_start(b) {
			while is_ident_cont(lx.peek()) { void lx.bump() }

			word := lx.src.slice(sp, lx.pos)
			out.append(Token(
				kind: keyword_kind(word), text: word, span: lx.span_from(sp, sl, sc)
			))
			continue
		}

		out.append(lx.scan_punct(diags))
	}

	out.append(Token(
		kind: TokKind.Eof,
		text: "",
		span: Span(
			file: file.clone(), offset: lx.pos, end: lx.pos, line: lx.line, col: lx.col
		),
	))
	return out
}

export fn decode_escape(raw &String) String {
	var sc = TextScanner(src: raw)
	var out = ""

	while not sc.is_done() {
		chunk := sc.take_until_byte(b'\\')
		out += chunk
		if not sc.eat_byte(b'\\') { break }

		esc := sc.read_byte()
		if esc == null { break }

		match esc {
			b'n' => out += "\n"
			b'r' => out += "\r"
			b't' => out += "\t"
			b'\\' => out += "\\"
			b'"' => out += "\""
			b'\'' => out += "'"
			b'0' => out += "\u{0}"
			_ => {
				out += "\\"
				out += raw.slice(sc.pos - 1, sc.pos)
			}
		}
	}

	return out
}

export fn decode_byte_lit(raw &String) UInt8 {
	bytes := raw.view_bytes()
	if bytes.is_empty() { return 0 }
	if bytes[0] != b'\\' { return bytes[0] }
	if bytes.length() < 2 { return b'\\' }

	return match bytes[1] {
		b'n' => b'\n'
		b'r' => b'\r'
		b't' => b'\t'
		b'\\' => b'\\'
		b'\'' => b'\''
		b'"' => b'"'
		b'0' => 0
		_ => bytes[1]
	}
}
