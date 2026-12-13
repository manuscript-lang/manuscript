import syntax_error from "@std/internal/template/error.ms"

// Template lexing: `tokenize` splits source into text and action tokens, and `lex`
// splits one action body into expression tokens.

export type Token {
	action Bool
	body String
	line UInt
}

export enum TokKind {
	Sym
	Word
	Str
	Num
	End
}

export type Tok {
	kind TokKind
	text String
}

// Whether the scalar that starts at byte `at` is a space, tab or line break.
fn is_blank_at(text &String, at UInt) Bool {
	code := text.scalar_at(at, -1)
	return code == 32 or code == 9 or code == 10 or code == 13
}

// An action's text up to the first closing delimiter, even when its body holds a
// literal opener, and the text after it.
type ActionText {
	raw, tail String
	closed Bool
}

fn read_action(pieces &List[String], var index &UInt) ActionText {
	var chunks = List[String]()

	while index < pieces.length() {
		piece := pieces[index]
		index += 1

		close := piece.index_of("}}")

		if close != null {
			chunks.append(piece.view(0, close).clone())
			return ActionText(
				raw: chunks.join("{{"),
				tail: piece.view((close) + 2, piece.length()).clone(), closed: true
			)
		}

		chunks.append(piece.clone())
	}

	return ActionText(raw: "", tail: "", closed: false)
}

// An action body without its `-` trim markers, and which sides asked for trimming.
type Trimmed {
	body String
	before, after Bool
}

fn trim_markers(raw &String) Trimmed {
	var body = raw.clone()
	var before = false
	var after = false

	if body.starts_with("-") and (body.length() == 1 or is_blank_at(body, 1)) {
		before = true
		body = body.view(1, body.length()).clone()
	}

	if (
		body.ends_with("-")
		and (body.length() == 1 or is_blank_at(body, body.length() - 2))
	) {
		after = true
		body = body.view(0, body.length() - 1).clone()
	}

	return Trimmed(body: body, before: before, after: after)
}

export fn tokenize(source &String) List[Token]! {
	var tokens = List[Token]()

	// Splitting once keeps lexing linear: each piece starts right after an opening
	// delimiter.
	pieces := source.split("{{")
	var literal = pieces[0].clone()
	var index UInt = 1
	var line UInt = 1
	var trim_next = false

	while index < pieces.length() {
		var text = literal.clone()
		if trim_next { text = text.trim_start().clone() }

		act := read_action(pieces, index)
		if not act.closed {
			return error(syntax_error(
				line: line + text.count("\n"), reason: "unterminated action"
			))
		}

		action_line := line + literal.count("\n")
		marks := trim_markers(act.raw)
		if marks.before { text = text.trim_end().clone() }
		trim_next = marks.after
		if not text.is_empty() {
			tokens.append(Token(action: false, body: text, line: line))
		}
		if not marks.body.trim().starts_with("#") {
			tokens.append(
				Token(
					action: true, body: marks.body.trim().clone(), line: action_line
				)
			)
		}
		line = action_line + act.raw.count("\n")
		literal = act.tail
	}

	var last = literal.clone()
	if trim_next { last = last.trim_start().clone() }
	tokens.append(Token(action: false, body: last, line: line))
	return ok(tokens)
}

fn is_blank(c &String) Bool {
	return c == " " or c == "\t" or c == "\n" or c == "\r"
}

export fn is_word_start(c &String) Bool {
	return c == "_" or (c >= "a" and c <= "z") or (c >= "A" and c <= "Z")
}

fn is_digit(c &String) Bool {
	return c >= "0" and c <= "9"
}

// A token and the index of the first character after it.
type Lexed {
	tok Tok
	next UInt
}

fn lex_symbol(chars &List[String], i UInt) Lexed? {
	c := chars[i]
	two := i + 1 < chars.length() and chars[i + 1] == "="
	if two and "=!<>".contains(c) {
		return Lexed(tok: Tok(kind: TokKind.Sym, text: f"{c}="), next: i + 2)
	}
	if "(),|<>".contains(c) {
		return Lexed(tok: Tok(kind: TokKind.Sym, text: c.clone()), next: i + 1)
	}

	return null
}

fn unescaped(e &String) String {
	if e == "n" { return "\n" }
	if e == "t" { return "\t" }

	return e.clone()
}

fn lex_string(chars &List[String], start, line UInt) Lexed! {
	var out = ""
	var i UInt = start + 1

	while i < chars.length() {
		if chars[i] == "\"" {
			return ok(Lexed(tok: Tok(kind: TokKind.Str, text: out), next: i + 1))
		}

		if chars[i] == "\\" and i + 1 < chars.length() {
			out += unescaped(chars[i + 1])
			i += 2
		} else {
			out += chars[i]
			i += 1
		}
	}

	return error(syntax_error(line: line, reason: "unterminated string"))
}

fn continues_token(kind TokKind, c &String) Bool {
	if kind == TokKind.Num { return is_digit(c) or c == "." }
	return is_word_start(c) or is_digit(c) or c == "."
}

// A number or word token: its first character, then every character `kind` continues
// with.
fn lex_span(chars &List[String], start UInt, kind TokKind) Lexed {
	var out = chars[start].clone()
	var i UInt = start + 1

	while i < chars.length() and continues_token(kind, chars[i]) {
		out = f"{out}{chars[i]}"
		i += 1
	}

	return Lexed(tok: Tok(kind: kind, text: out), next: i)
}

fn starts_number(chars &List[String], i UInt) Bool {
	if is_digit(chars[i]) { return true }
	return chars[i] == "-" and i + 1 < chars.length() and is_digit(chars[i + 1])
}

fn lex_token(chars &List[String], i, line UInt) Lexed! {
	symbol := lex_symbol(chars, i)
	if symbol != null { return ok(symbol) }
	if chars[i] == "\"" { return lex_string(chars, i, line) }
	if starts_number(chars, i) { return ok(lex_span(chars, i, TokKind.Num)) }
	if is_word_start(chars[i]) { return ok(lex_span(chars, i, TokKind.Word)) }

	return error(syntax_error(line: line, reason: "unexpected character"))
}

export fn lex(text &String, line UInt) List[Tok]! {
	var toks = List[Tok]()
	chars := text.chars()
	var i UInt = 0

	while i < chars.length() {
		if is_blank(chars[i]) {
			i += 1
			continue
		}

		lexed := lex_token(chars, i, line)?
		toks.append(lexed.tok.clone())
		i = lexed.next
	}

	return ok(toks)
}
