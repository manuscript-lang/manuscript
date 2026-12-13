import (
	JsonValue from "@std/data/json.ms",

	Branch, Expr, Node, Operator from "@std/internal/template/ast.ms",
	syntax_error from "@std/internal/template/error.ms",
	Tok, TokKind, Token, is_word_start, lex from "@std/internal/template/lex.ms",
)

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
