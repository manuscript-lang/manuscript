// Recursive-descent + precedence-climbing parser producing a packed SoA Ast.
import (
	AST_NONE,
	Ast,
	BOP_ADD,
	BOP_AND,
	BOP_DIV,
	BOP_EQ,
	BOP_GE,
	BOP_GT,
	BOP_LE,
	BOP_LT,
	BOP_MOD,
	BOP_MUL,
	BOP_NE,
	BOP_OR,
	BOP_SUB,
	NK_ASSIGN,
	NK_BINARY,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_CALL,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_IDENT,
	NK_IF,
	NK_INT_LIT,
	NK_LET,
	NK_RETURN,
	NK_STR_LIT,
	NK_UNARY,
	NK_VAR,
	NK_WHILE,
	UOP_NEG,
	UOP_NOT,
	ast_new from "./ast.ms",
	lex from "./lexer.ms",
	Diagnostic, Span from "./span.ms",
	TK_AND,
	TK_ARROW,
	TK_BANG_EQ,
	TK_COLON_EQ,
	TK_COMMA,
	TK_ELSE,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_EXPORT,
	TK_FALSE,
	TK_FN,
	TK_GT,
	TK_GT_EQ,
	TK_IDENT,
	TK_IF,
	TK_INT,
	TK_LBRACE,
	TK_LPAREN,
	TK_LT,
	TK_LT_EQ,
	TK_MINUS,
	TK_MINUS_EQ,
	TK_NEWLINE,
	TK_NOT,
	TK_OR,
	TK_PERCENT,
	TK_PLUS,
	TK_PLUS_EQ,
	TK_RBRACE,
	TK_RETURN,
	TK_RPAREN,
	TK_SLASH,
	TK_STAR,
	TK_STRING,
	TK_TRUE,
	TK_VAR,
	TK_WHILE,
	TokenList from "./token.ms",
)

type Parser {
	file UInt32
	source String
	tokens TokenList
	pos Int
	ast Ast
}

fn Parser.peek() UInt8 {
	if self.pos >= self.tokens.length() { return TK_EOF }
	return self.tokens.kinds[self.pos]
}

fn Parser.peek_at(offset Int) UInt8 {
	at := self.pos + offset
	if at >= self.tokens.length() { return TK_EOF }

	return self.tokens.kinds[at]
}

fn Parser.cur_span() Span {
	if self.pos >= self.tokens.length() {
		end := self.source.length().to_uint32() or 0
		return Span(self.file, end, end)
	}

	return Span(self.file, self.tokens.starts[self.pos], self.tokens.ends[self.pos])
}

fn Parser.tok_text(idx Int) String {
	s := self.tokens.starts[idx].to_int()
	e := self.tokens.ends[idx].to_int()
	return self.source.slice(s, e)
}

fn var Parser.advance() Int {
	idx := self.pos
	if self.pos < self.tokens.length() { self.pos += 1 }
	return idx
}

fn var Parser.intern_advance() UInt32 {
	idx := self.advance()
	text := self.tok_text(idx)
	return self.ast.strings.intern(text)
}

fn var Parser.skip_newlines() Void {
	while self.peek() == TK_NEWLINE {
		self.pos += 1
	}
}

fn var Parser.error(message String) Void {
	self.ast.diags.append(Diagnostic("parse", self.cur_span(), message.clone()))
}

fn var Parser.expect(kind UInt8, what String) Bool {
	if self.peek() == kind {
		self.pos += 1
		return true
	}

	self.error(f"expected {what}")
	return false
}

fn var Parser.parse_fn(exported Bool) UInt32 {
	start := self.cur_span().start
	_fn_tok := self.advance()

	if self.peek() != TK_IDENT {
		self.error("expected function name")
		return AST_NONE
	}

	name_idx := self.advance()
	name_id := self.ast.strings.intern(self.tok_text(name_idx))
	if not self.expect(TK_LPAREN, "`(`") { return AST_NONE }

	var pnames = List[UInt32]()
	var ptypes = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
		if self.peek() != TK_IDENT {
			self.error("expected parameter name")
			break
		}

		pn := self.intern_advance()

		if self.peek() != TK_IDENT {
			self.error("expected parameter type")
			break
		}

		pt := self.intern_advance()
		pnames.append(pn)
		ptypes.append(pt)
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	_rp := self.expect(TK_RPAREN, "`)`")

	if self.peek() != TK_IDENT {
		self.error("expected return type")
		return AST_NONE
	}

	ret_id := self.intern_advance()
	var body = AST_NONE

	if self.peek() == TK_ARROW {
		arrow_span := self.cur_span()
		self.pos += 1

		expr := self.parse_expr(1)
		ret_node := self.ast.add_node(NK_RETURN, expr, 0, arrow_span.clone())
		ex := self.ast.push_extra(ret_node)
		body = self.ast.add_node(NK_BLOCK, ex, 1, arrow_span)
	} else {
		body = self.parse_block()
	}

	flags UInt32 := if exported { 1 } else { 0 }
	extra_idx := self.ast.push_extra(ret_id)
	_f := self.ast.push_extra(flags)
	_pc := self.ast.push_extra(pnames.length().to_uint32() or 0)

	for i in 0..pnames.length() {
		_a := self.ast.push_extra(pnames[i])
		_b := self.ast.push_extra(ptypes[i])
	}

	_bd := self.ast.push_extra(body)
	end := self.cur_span().end
	return self.ast.add_node(
		NK_FN_DECL,
		name_id,
		extra_idx,
		Span(self.file, start, end),
	)
}

fn var Parser.parse_block() UInt32 {
	start := self.cur_span().start
	if not self.expect(TK_LBRACE, "`{`") { return AST_NONE }

	var stmts = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RBRACE and self.peek() != TK_EOF {
		stmt := self.parse_stmt()
		if stmt != AST_NONE { stmts.append(stmt) }
		self.skip_newlines()
	}

	end := self.cur_span().end
	_rb := self.expect(TK_RBRACE, "`}`")
	ex := self.ast.extra.length().to_uint32() or 0
	for s in stmts {
		_p := self.ast.push_extra(s)
	}
	return self.ast.add_node(
		NK_BLOCK,
		ex,
		stmts.length().to_uint32() or 0,
		Span(self.file, start, end),
	)
}

fn var Parser.parse_stmt() UInt32 {
	k := self.peek()
	start := self.cur_span().start

	if k == TK_RETURN {
		self.pos += 1

		var expr = AST_NONE
		if (
			self.peek() != TK_NEWLINE
			and self.peek() != TK_RBRACE
			and self.peek() != TK_EOF
		) {
			expr = self.parse_expr(1)
		}
		return self.ast.add_node(
			NK_RETURN,
			expr,
			0,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_VAR {
		self.pos += 1

		if self.peek() != TK_IDENT {
			self.error("expected variable name after `var`")
			return AST_NONE
		}

		name_id := self.intern_advance()
		_eq := self.expect(TK_EQ, "`=`")
		init := self.parse_expr(1)
		return self.ast.add_node(
			NK_VAR,
			name_id,
			init,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_WHILE {
		self.pos += 1

		cond := self.parse_expr(1)
		body := self.parse_block()
		return self.ast.add_node(
			NK_WHILE,
			cond,
			body,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_IDENT and self.peek_at(1) == TK_COLON_EQ {
		name_id := self.intern_advance()
		self.pos += 1

		init := self.parse_expr(1)
		return self.ast.add_node(
			NK_LET,
			name_id,
			init,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if (
		k == TK_IDENT
		and (
			self.peek_at(1) == TK_EQ
			or self.peek_at(1) == TK_PLUS_EQ
			or self.peek_at(1) == TK_MINUS_EQ
		)
	) {
		name_idx := self.advance()
		name_id := self.ast.strings.intern(self.tok_text(name_idx))
		op_tok := self.peek()
		op_span := self.cur_span()
		self.pos += 1

		rhs := self.parse_expr(1)
		var value = rhs

		if op_tok == TK_PLUS_EQ or op_tok == TK_MINUS_EQ {
			lhs_ident := self.ast.add_node(NK_IDENT, name_id, 0, op_span.clone())
			bop := if op_tok == TK_PLUS_EQ { BOP_ADD } else { BOP_SUB }
			ex := self.ast.push_extra(lhs_ident)
			_r := self.ast.push_extra(rhs)
			value = self.ast.add_node(NK_BINARY, bop, ex, op_span)
		}

		return self.ast.add_node(
			NK_ASSIGN,
			name_id,
			value,
			Span(self.file, start, self.cur_span().end),
		)
	}

	expr := self.parse_expr(1)
	return self.ast.add_node(
		NK_EXPR_STMT,
		expr,
		0,
		Span(self.file, start, self.cur_span().end),
	)
}

fn binop_prec(kind UInt8) Int {
	if kind == TK_OR { return 1 }
	if kind == TK_AND { return 2 }
	if kind == TK_EQ_EQ or kind == TK_BANG_EQ { return 3 }
	if kind == TK_LT or kind == TK_LT_EQ or kind == TK_GT or kind == TK_GT_EQ { return 4 }
	if kind == TK_PLUS or kind == TK_MINUS { return 5 }
	if kind == TK_STAR or kind == TK_SLASH or kind == TK_PERCENT { return 6 }

	return 0
}

fn binop_code(kind UInt8) UInt32 {
	if kind == TK_PLUS { return BOP_ADD }
	if kind == TK_MINUS { return BOP_SUB }
	if kind == TK_STAR { return BOP_MUL }
	if kind == TK_SLASH { return BOP_DIV }
	if kind == TK_PERCENT { return BOP_MOD }
	if kind == TK_EQ_EQ { return BOP_EQ }
	if kind == TK_BANG_EQ { return BOP_NE }
	if kind == TK_LT { return BOP_LT }
	if kind == TK_LT_EQ { return BOP_LE }
	if kind == TK_GT { return BOP_GT }
	if kind == TK_GT_EQ { return BOP_GE }
	if kind == TK_AND { return BOP_AND }

	return BOP_OR
}

fn var Parser.parse_expr(min_prec Int) UInt32 {
	var left = self.parse_unary()

	while true {
		k := self.peek()
		prec := binop_prec(k)
		if prec < min_prec { break }

		span := self.cur_span()
		self.pos += 1

		right := self.parse_expr(prec + 1)
		ex := self.ast.push_extra(left)
		_r := self.ast.push_extra(right)
		left = self.ast.add_node(NK_BINARY, binop_code(k), ex, span)
	}

	return left
}

fn var Parser.parse_unary() UInt32 {
	k := self.peek()

	if k == TK_MINUS or k == TK_NOT {
		span := self.cur_span()
		self.pos += 1

		operand := self.parse_unary()
		op := if k == TK_MINUS { UOP_NEG } else { UOP_NOT }
		return self.ast.add_node(NK_UNARY, op, operand, span)
	}

	return self.parse_primary()
}

fn var Parser.parse_primary() UInt32 {
	k := self.peek()
	span := self.cur_span()

	if k == TK_INT {
		idx := self.advance()
		raw := self.tok_text(idx).replace("_", "")
		parsed := raw.parse_int()

		if parsed == null {
			self.error("invalid integer literal")
			return AST_NONE
		}

		int_id := self.ast.add_int(parsed)
		return self.ast.add_node(NK_INT_LIT, int_id, 0, span)
	}

	if k == TK_TRUE or k == TK_FALSE {
		self.pos += 1

		flag UInt32 := if k == TK_TRUE { 1 } else { 0 }
		return self.ast.add_node(NK_BOOL_LIT, flag, 0, span)
	}

	if k == TK_STRING {
		idx := self.advance()
		raw := self.tok_text(idx)
		inner := if raw.length() >= 2 {
			raw.slice(1, raw.length() - 1)
		} else {
			""
		}
		str_id := self.ast.strings.intern(inner)
		return self.ast.add_node(NK_STR_LIT, str_id, 0, span)
	}

	if k == TK_IF {
		return self.parse_if()
	}

	if k == TK_LPAREN {
		self.pos += 1

		inner := self.parse_expr(1)
		_rp := self.expect(TK_RPAREN, "`)`")
		return inner
	}

	if k == TK_IDENT {
		idx := self.advance()
		name_id := self.ast.strings.intern(self.tok_text(idx))

		if self.peek() == TK_LPAREN {
			self.pos += 1

			var args = List[UInt32]()
			self.skip_newlines()

			while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
				args.append(self.parse_expr(1))
				self.skip_newlines()

				if self.peek() == TK_COMMA {
					self.pos += 1
					self.skip_newlines()
				} else {
					break
				}
			}

			_rp := self.expect(TK_RPAREN, "`)`")
			ex := self.ast.push_extra(args.length().to_uint32() or 0)
			for arg in args {
				_a := self.ast.push_extra(arg)
			}
			return self.ast.add_node(
				NK_CALL,
				name_id,
				ex,
				Span(self.file, span.start, self.cur_span().end),
			)
		}

		return self.ast.add_node(NK_IDENT, name_id, 0, span)
	}

	self.error("expected expression")
	self.pos += 1
	return AST_NONE
}

fn var Parser.parse_if() UInt32 {
	start := self.cur_span().start
	self.pos += 1

	cond := self.parse_expr(1)
	then_node := self.parse_block()
	var else_node = AST_NONE

	if self.peek() == TK_ELSE {
		self.pos += 1

		if self.peek() == TK_IF {
			else_node = self.parse_if()
		} else {
			else_node = self.parse_block()
		}
	}

	ex := self.ast.push_extra(then_node)
	_e := self.ast.push_extra(else_node)
	return self.ast.add_node(
		NK_IF,
		cond,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
}

export fn parse(file UInt32, source String) Ast {
	lexed := lex(file, source)
	var ast = ast_new()
	ast.diags.append_all(lexed.diags.clone())

	var parser = Parser(file, source.clone(), lexed.tokens, 0, ast)
	parser.skip_newlines()

	while parser.peek() != TK_EOF {
		var exported = false

		if parser.peek() == TK_EXPORT {
			exported = true
			parser.pos += 1
		}

		if parser.peek() == TK_FN {
			decl := parser.parse_fn(exported)
			if decl != AST_NONE { parser.ast.decls.append(decl) }
		} else {
			parser.error("expected declaration")
			parser.pos += 1
		}

		parser.skip_newlines()
	}

	return parser.ast
}
