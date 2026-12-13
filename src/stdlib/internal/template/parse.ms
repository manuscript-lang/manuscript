import JsonValue from "@std/data/json.ms"

// Template errors. Each message names the line, path, filter or partial but never
// echoes values.

export fn syntax_error(line UInt, reason &String) Error {
	return Error(
		f"template: line {line}: {reason}", kind: "EBADMSG",
		details: {"line": f"{line}"}
	)
}

export fn missing_value_error(path &String) Error {
	return Error(
		f"template: no value for {path}", kind: "ENOENT",
		details: {"path": path.clone()}
	)
}

export fn invalid_filter_error(name, reason &String) Error {
	return Error(
		f"template: filter {name}: {reason}", kind: "EINVAL",
		details: {"filter": name.clone()}
	)
}

export fn partial_depth_error(name String, limit UInt) Error {
	return Error(
		f"template: partial {name} is nested more than {limit} deep; a partial may include itself",
		kind: "EOVERFLOW",
		details: {"partial": name},
	)
}

export fn unknown_partial_error(name String) Error {
	return Error(
		f"template: unknown partial {name}", kind: "ENOENT", details: {"partial": name}
	)
}

// The parsed form of a template, shared by the parser and the renderer.

// A comparison or logical operator of an expression.
export enum Operator {
	Not
	And
	Or
	Eq
	Ne
	Lt
	Le
	Gt
	Ge
}

// A parsed template expression: a literal, a path, a filter call or an operator.
export enum Expr {
	// A literal string, number, boolean or null written in the template.
	Literal(
		// The literal as a JSON value.
		value JsonValue
	)
	// A dotted path whose first name is a loop variable or a root member.
	Path(
		// The names between the dots, in order.
		parts List[String]
	)
	// A filter applied to its first argument; later arguments are the filter's own.
	Call(
		// The filter name, one of the documented filters.
		name String,
		// The filtered value followed by the filter arguments.
		args List[Expr]
	)
	// A comparison or logical operator over one or two operands.
	Op(
		op Operator,
		// The operands, in source order.
		args List[Expr]
	)
}

// One `if` or `else if` arm of a conditional node. Internal to the engine.
export type Branch {
	// Condition that selects this arm when true.
	cond Expr
	// Nodes rendered when the condition holds.
	body List[Node]
}

// A parsed template node: text, a printed value, a conditional, a loop or an include.
export enum Node {
	// Literal text copied to the output.
	Text(
		// The text between actions, after trim markers.
		text String
	)
	// A value printed to the output.
	Emit(
		// The expression whose value is printed.
		expr Expr,
		// True when the printed text is HTML-escaped.
		escape Bool
	)
	// A conditional with its arms and optional final branch.
	If(
		// Arms tried in order; the first true condition renders.
		branches List[Branch],
		// Nodes rendered when no arm holds.
		otherwise List[Node]
	)
	// A loop over a list or object.
	Each(
		// First loop name: the item, or the position or key when `second` is set.
		first String,
		// Second loop name, or empty text for a single-name loop.
		second String,
		// Expression that yields the list or object being walked.
		source Expr,
		// Nodes rendered once per element.
		body List[Node],
		// Nodes rendered when the collection is empty.
		otherwise List[Node]
	)
	// Renders a named partial in the current scope.
	Include(
		// Expression that yields the partial's name.
		name Expr
	)
}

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
		if chars[i] == " " or chars[i] == "\t" or chars[i] == "\n" or chars[i] == "\r" {
			i += 1
			continue
		}

		lexed := lex_token(chars, i, line)?
		toks.append(lexed.tok.clone())
		i = lexed.next
	}

	return ok(toks)
}

// Template parsing: `parse_expr` reads one action's expression, and `Builder` assembles
// the token stream into nodes.

// The filters, each with how many arguments it takes besides its input (checked when
// compiling).
FILTER_ARITY Map[String, UInt] := {
	"upper": 0, "lower": 0, "trim": 0, "title": 0, "length": 0, "json": 0, "escape": 0,
	"raw": 0, "first": 0, "last": 0, "reverse": 0, "keys": 0, "join": 1, "default": 1,
	"contains": 1, "truncate": 1, "replace": 2
}
MAX_DEPTH UInt := 64

// The comparison a symbol token writes, or null when it is not one.
fn comparison_of(t &Tok) Operator? {
	if t.kind != TokKind.Sym { return null }

	return match t.text.view(0, t.text.length()) {
		"==" => Operator.Eq
		"!=" => Operator.Ne
		"<" => Operator.Lt
		"<=" => Operator.Le
		">" => Operator.Gt
		">=" => Operator.Ge
		_ => null
	}
}

type ExprParser {
	toks List[Tok]
	end Tok
	at, line UInt
}

fn hold ExprParser.peek() &Tok {
	if self.at < self.toks.length() { return self.toks[self.at] }
	return self.end
}

fn ExprParser.is_sym(text &String) Bool {
	t := self.peek()
	return t.kind == TokKind.Sym and t.text == text
}

fn ExprParser.is_word(text &String) Bool {
	t := self.peek()
	return t.kind == TokKind.Word and t.text == text
}

fn ExprParser.fail(reason &String) Error {
	return syntax_error(line: self.line, reason: reason)
}

fn var ExprParser.or_expr() Expr! {
	var left = self.and_expr()?

	while self.is_word("or") {
		self.at += 1

		right := self.and_expr()?
		left = Expr.Op(Operator.Or, [left, right])
	}

	return ok(left)
}

fn var ExprParser.and_expr() Expr! {
	var left = self.not_expr()?

	while self.is_word("and") {
		self.at += 1

		right := self.not_expr()?
		left = Expr.Op(Operator.And, [left, right])
	}

	return ok(left)
}

fn var ExprParser.not_expr() Expr! {
	if self.is_word("not") {
		self.at += 1

		inner := self.not_expr()?
		return ok(Expr.Op(Operator.Not, [inner]))
	}

	return self.compare()
}

fn var ExprParser.compare() Expr! {
	left := self.filtered()?
	t := self.peek().clone()
	comparison := comparison_of(t)
	if comparison == null { return ok(left) }

	self.at += 1

	right := self.filtered()?
	return ok(Expr.Op(comparison, [left, right]))
}

// The arguments of a filter call: its input followed by any parenthesized arguments.
fn var ExprParser.call_args(input Expr) List[Expr]! {
	var args = [input]
	if not self.is_sym("(") { return ok(args) }

	self.at += 1

	while not self.is_sym(")") {
		args.append(self.or_expr()?)

		if self.is_sym(",") {
			self.at += 1
		} else if not self.is_sym(")") {
			return error(self.fail("expected , or )"))
		}
	}

	self.at += 1
	return ok(args)
}

// Parses the filter after a `|` and applies it to `input`.
fn var ExprParser.filter_call(input Expr) Expr! {
	name := self.peek().clone()
	wanted := FILTER_ARITY.get(name.text)
	if name.kind != TokKind.Word or wanted == null {
		return error(self.fail("unknown filter"))
	}

	self.at += 1

	args := self.call_args(input)?
	if args.length() - 1 != wanted {
		return error(self.fail(
			f"filter {name.text} takes {wanted} argument(s), found {args.length() - 1}"
		))
	}

	return ok(Expr.Call(name.text, args))
}

fn var ExprParser.filtered() Expr! {
	var value = self.primary()?

	while self.is_sym("|") {
		self.at += 1
		value = self.filter_call(value)?
	}

	return ok(value)
}

fn ExprParser.word_value(t &Tok) Expr! {
	if t.text == "true" { return ok(Expr.Literal(JsonValue.BoolValue(true))) }
	if t.text == "false" { return ok(Expr.Literal(JsonValue.BoolValue(false))) }
	if t.text == "null" { return ok(Expr.Literal(JsonValue.Null)) }
	if t.text == "and" or t.text == "or" or t.text == "not" {
		return error(self.fail("unexpected operator"))
	}

	return ok(Expr.Path(t.text.split(".").clone()))
}

fn var ExprParser.primary() Expr! {
	t := self.peek().clone()
	self.at += 1
	if t.kind == TokKind.Str {
		return ok(Expr.Literal(JsonValue.StringValue(t.text)))
	}
	if t.kind == TokKind.Num {
		return ok(Expr.Literal(JsonValue.NumberValue(t.text)))
	}

	if t.kind == TokKind.Sym and t.text == "(" {
		inner := self.or_expr()?
		if not self.is_sym(")") { return error(self.fail("expected )")) }

		self.at += 1
		return ok(inner)
	}

	if t.kind == TokKind.Word { return self.word_value(t) }

	return error(self.fail("expected a value"))
}

fn parse_expr(text &String, line UInt) Expr! {
	toks := lex(text, line)?
	var parser = ExprParser(
		toks: toks, end: Tok(kind: TokKind.End, text: ""), at: 0, line: line
	)
	if parser.toks.is_empty() {
		return error(syntax_error(line: line, reason: "empty action"))
	}

	expr := parser.or_expr()?
	if parser.at < parser.toks.length() {
		return error(
			syntax_error(
				line: line, reason: "unexpected text after expression"
			)
		)
	}

	return ok(expr)
}

// What closes a block: the end of the input, or an `end`, `else` or `else if` action.
export enum Closing {
	Input
	End
	Else
	ElseIf
}

// The action text that closes the block, as a template writes it.
fn Closing.text() String {
	return match self {
		Input => ""
		End => "end"
		Else => "else"
		ElseIf => "else if"
	}
}

export type BlockEnd {
	nodes List[Node]
	end Closing
	cond String
	line UInt
}

// The block terminator an action word stands for, or `Input` when it closes nothing.
fn closing_kind(word, rest &String) Closing {
	if word == "end" { return Closing.End }
	if word != "else" { return Closing.Input }
	if first_word(rest) == "if" { return Closing.ElseIf }

	return Closing.Else
}

fn valid_loop_name(name &String) Bool {
	if name.is_empty() or name.contains(".") { return false }
	return is_word_start(name.chars()[0])
}

fn valid_loop_names(first, second &String, two Bool) Bool {
	if not valid_loop_name(first) { return false }
	return not two or valid_loop_name(second)
}

export type Builder {
	tokens List[Token]
	at UInt
	html Bool
}

fn var Builder.statement(word, rest &String, token &Token, depth UInt) Node! {
	if word == "if" { return self.conditional(rest, token.line, depth) }
	if word == "for" { return self.for_block(rest, token.line, depth) }
	if word == "include" {
		return ok(Node.Include(parse_expr(rest, token.line)?))
	}

	return self.emit(token.body, token.line)
}

fn var Builder.block(depth UInt) BlockEnd! {
	var nodes = List[Node]()
	if depth > MAX_DEPTH {
		return error(syntax_error(line: 0, reason: "nested too deeply"))
	}

	while self.at < self.tokens.length() {
		token := self.tokens[self.at].clone()
		self.at += 1

		if not token.action {
			nodes.append(Node.Text(token.body))
			continue
		}

		word := first_word(token.body)
		rest := after_word(token.body)
		kind := closing_kind(word, rest)
		cond := if kind == Closing.ElseIf { after_word(rest) } else { "" }
		if kind != Closing.Input {
			return ok(BlockEnd(nodes: nodes, end: kind, cond: cond, line: token.line))
		}

		nodes.append(self.statement(word, rest, token, depth)?)
	}

	return ok(BlockEnd(nodes: nodes, end: Closing.Input, cond: "", line: 0))
}

fn Builder.emit(body &String, line UInt) Node! {
	var expr = parse_expr(body, line)?
	var escape_output = self.html
	last := trailing_filter(expr)

	if last == "raw" {
		escape_output = false
		expr = strip_filter(expr)
	} else if last == "escape" and self.html {
		expr = strip_filter(expr)
	}

	return ok(Node.Emit(expr, escape_output))
}

// Parses the branch after an `else` up to its `end`; `reason` is the error when the
// block never ends.
fn var Builder.final_branch(line, depth UInt, reason &String) List[Node]! {
	tail := self.block(depth + 1)?
	if tail.end != Closing.End {
		return error(syntax_error(line: line, reason: reason))
	}

	return ok(tail.nodes)
}

fn var Builder.conditional(cond &String, line, depth UInt) Node! {
	var branches = List[Branch]()
	var otherwise = List[Node]()
	var guard = parse_expr(cond, line)?

	while true {
		done := self.block(depth + 1)?
		branches.append(Branch(cond: guard, body: done.nodes.clone()))
		if done.end == Closing.End { break }

		if done.end == Closing.ElseIf {
			guard = parse_expr(done.cond, done.line)?
			continue
		}

		if done.end == Closing.Else {
			otherwise = self.final_branch(done.line, depth, "if needs end")?
			break
		}

		return error(syntax_error(line: line, reason: "if needs end"))
	}

	return ok(Node.If(branches, otherwise))
}

fn var Builder.for_block(header &String, line, depth UInt) Node! {
	at := header.index_of(" in ")
	if at == null {
		return error(syntax_error(line: line, reason: "for needs `name in value`"))
	}

	names := header.view(0, at).split(",")
	if names.length() > 2 {
		return error(syntax_error(line: line, reason: "for takes one or two names"))
	}

	first := names[0].trim().clone()
	second := if names.length() == 2 { names[1].trim().clone() } else { "" }
	if not valid_loop_names(first, second, names.length() == 2) {
		return error(syntax_error(line: line, reason: "bad loop name"))
	}

	source := parse_expr(header.view((at) + 4, header.length()), line)?
	body := self.block(depth + 1)?
	var otherwise = List[Node]()

	if body.end == Closing.Else {
		otherwise = self.final_branch(line, depth, "for needs end")?
	} else if body.end != Closing.End {
		return error(syntax_error(line: line, reason: "for needs end"))
	}

	return ok(Node.Each(first, second, source, body.nodes, otherwise))
}

fn first_word(body &String) String {
	space := body.index_of(" ")
	if space == null { return body.trim().clone() }

	return body.view(0, space).trim().clone()
}

fn after_word(body &String) String {
	return body.view(first_word(body).length(), body.length()).trim().clone()
}

fn trailing_filter(expr &Expr) String {
	return match expr {
		Call(name, _) => name.clone()
		_ => ""
	}
}

fn strip_filter(expr Expr) Expr {
	return match expr {
		Call(_, args) => args[0].clone()
		_ => expr
	}
}

// The nodes of template `source`; a block left open or closed too early is a syntax
// error.
export fn template_compile(source &String, html Bool) List[Node]! {
	tokens := tokenize(source)?
	var builder = Builder(tokens: tokens, at: 0, html: html)
	done := builder.block(0)?
	if done.end != Closing.Input {
		return error(
			syntax_error(
				line: done.line, reason: f"unexpected {done.end.text()}"
			)
		)
	}

	return ok(done.nodes)
}
