// Full recursive-descent + Pratt parser producing a packed SoA Ast.
// Covers 100% of Manuscript declarations, types, statements, patterns, and expressions.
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
	BOP_PIPE,
	BOP_RANGE,
	BOP_SUB,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_CONTINUE,
	NK_ENUM_DECL,
	NK_EXPR_STMT,
	NK_EXTERN_TYPE,
	NK_FLOAT_LIT,
	NK_FN_DECL,
	NK_FOR,
	NK_FSTR_LIT,
	NK_IDENT,
	NK_IF,
	NK_IMPORT_DECL,
	NK_INDEX,
	NK_INTERFACE_DECL,
	NK_INT_LIT,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_NULL_LIT,
	NK_RETURN,
	NK_STR_LIT,
	NK_TEST_DECL,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_ALIAS,
	NK_TYPE_APPLY,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF,
	NK_UNARY,
	NK_VAR,
	NK_VOID_LIT,
	NK_VOID_STMT,
	NK_WHILE,
	TypeParamList,
	UOP_NEG,
	UOP_NOT,
	UOP_POS,
	ast_new,
	dedent_multiline from "./ast.ms",
	NO_BITWISE_HINT from "./lex_helpers.ms",
	lex, lex_strict, unlexable_source from "./lexer.ms",
	ASSIGN_TARGET_MSG,
	CLOSURE_FN_ARROW_MSG,
	CLOSURE_FN_BLOCK_MSG,
	CLOSURE_ONE_LINE_MSG,
	CLOSURE_TYPED_MSG,
	COMMA_STATEMENT_MSG,
	COMPARE_CHAIN_MSG,
	EMPTY_BLOCK_MSG,
	ENUM_BODY_MSG,
	ENUM_DEFAULT_MSG,
	ENUM_ELLIPSIS_MSG,
	ENUM_EMPTY_MSG,
	EXPORT_MISUSE_MSG,
	EXTERN_BODY_MSG,
	FOR_COMMA_MSG,
	FOR_VAR_MSG,
	IF_LET_MSG,
	IMPL_REMOVED,
	IMPORT_BRACES_MSG,
	INTERFACE_EMPTY_MSG,
	INTERFACE_MEMBER_MSG,
	MATCH_GUARD_MSG,
	NO_DEFAULT_MSG,
	PATTERN_PIPE_MSG,
	RANGE_CHAIN_MSG,
	SLICE_MSG,
	STANDALONE_MSG,
	TRY_REMOVED,
	TUPLE_MSG,
	VAR_ARGUMENT_MSG,
	WHILE_BINDING_MSG,
	describe_expected_kind,
	describe_token,
	end_hint,
	expression_hint,
	foreign_decl_advice,
	foreign_keyword_advice,
	need_name_hint,
	need_token_hint,
	pipe_step_error from "./parse_diag.ms",
	parse_partial from "./partial.ms",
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
	is_contextual_name from "./token.ms",
)

type Parser {
	file UInt32
	source String
	tokens TokenList
	pos Int
	ast Ast
	no_brace Bool
	paren_depth Int
	// Set by the first error after the last resync; later errors are cascades and are
	// dropped.
	panicking Bool
	panic_pos Int
	// Set once a block has recovered a statement; the statements around it are cut
	// short by that error, so their own errors are dropped.
	tainted Bool
	// Whether the function declaration parsed last had a receiver.
	fn_is_method Bool
	// Whether a bare value may stand as a statement (match arms and `if` expressions).
	value_ok Bool
	// Token index where the statement being parsed began; tells `if` statements from
	// `if` expressions.
	stmt_pos Int
	// Set between a `bench` header and its body block: that block's last statement may
	// stand as a bare value, which the driver keeps so the work that computed it stays
	// in the program.
	bench_next Bool = false
	// Whether the block being parsed is a bench body.
	bench_body Bool = false
	// Whether the block parsed last was a `{ ... }` bodiless stub.
	ellipsis_body Bool = false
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

fn Parser.peek_non_nl() UInt8 {
	var i = self.pos
	while i < self.tokens.length() and self.tokens.kinds[i] == TK_NEWLINE {
		i += 1
	}
	if i >= self.tokens.length() { return TK_EOF }

	return self.tokens.kinds[i]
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

fn Parser.peek_word() String {
	if self.pos >= self.tokens.length() { return "" }
	return self.tok_text(self.pos)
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

fn Parser.has_error() Bool => self.panicking

fn Parser.tok_span(idx Int) Span {
	if idx < 0 or idx >= self.tokens.length() {
		end := self.source.length().to_uint32() or 0
		return Span(self.file, end, end)
	}

	return Span(self.file, self.tokens.starts[idx], self.tokens.ends[idx])
}

// Starts dropping errors until the next resync. Whether this error is worth reporting.
fn var Parser.enter_panic() Bool {
	self.panicking = true
	self.panic_pos = self.pos
	if self.tainted or self.peek() == TK_INVALID { return false }

	// The lexer already named the mistake just before this point.
	return self.pos == 0 or self.tokens.kinds[self.pos - 1] != TK_INVALID
}

fn var Parser.error(message String) Void {
	if self.has_error() { return }
	if not self.enter_panic() { return }

	self.ast.diags.append(
		Diagnostic(
			"parse",
			self.cur_span(),
			message.clone(),
			code: "MS1000",
			has_end: true,
		)
	)
}

fn var Parser.error_at(move sp Span, message String) Void {
	if self.has_error() { return }
	if not self.enter_panic() { return }

	self.ast.diags.append(
		Diagnostic("parse", sp, message.clone(), code: "MS1000", has_end: true)
	)
}

fn var Parser.error_point(move sp Span, message String) Void {
	if self.has_error() { return }
	if not self.enter_panic() { return }

	self.ast.diags.append(Diagnostic("parse", sp, message.clone(), code: "MS1000"))
}

fn var Parser.error_fix(move sp Span, message, rep String) Void {
	if self.has_error() { return }
	if not self.enter_panic() { return }

	self.ast.diags.append(
		Diagnostic(
			"parse",
			sp.clone(),
			message.clone(),
			code: "MS1000",
			has_end: true,
			has_fix: true,
			fix_span: sp,
			fix_replacement: rep.clone(),
		)
	)
}

fn var Parser.error_word_op(first_idx, last_idx Int, message, word String) Void {
	if self.has_error() { return }

	lo := self.tokens.starts[first_idx].to_int()
	hi := self.tokens.ends[last_idx].to_int()
	bytes := self.source.view_bytes()
	var rep = word.clone()

	if lo > 0 {
		pb := bytes.get(lo - 1)
		if (
			(pb >= 65 and pb <= 90)
			or (pb >= 97 and pb <= 122)
			or (pb >= 48 and pb <= 57)
			or pb == 95
		) {
			rep = f" {rep}"
		}
	}

	if hi < bytes.length() {
		nb := bytes.get(hi)
		if (
			(nb >= 65 and nb <= 90)
			or (nb >= 97 and nb <= 122)
			or (nb >= 48 and nb <= 57)
			or nb == 95
		) {
			rep = f"{rep} "
		}
	}

	sp := Span(self.file, lo.to_uint32() or 0, hi.to_uint32() or 0)
	self.error_fix(sp, message, rep)
}

fn var Parser.expect(kind UInt8, _what String) Bool {
	if self.peek() == kind {
		self.pos += 1
		return true
	}

	prev_kind := if self.pos > 0 { self.tokens.kinds[self.pos - 1] } else { TK_EOF }
	found_kind := self.peek()
	found_text := self.peek_word()
	exp_str := describe_expected_kind(kind)
	found_str := describe_token(found_kind, found_text)
	hint := need_token_hint(kind, prev_kind, found_kind, found_text)

	// An operator-and-`=` token is the operator then the `=`, which is how it is named.
	op_kind := self.compound_operator(found_kind)

	if op_kind != TK_INVALID {
		at := self.cur_span()
		self.error_at(
			Span(self.file, at.start, at.start + 1),
			f"expected {exp_str}, found {describe_token(op_kind, "")}{hint}",
		)
		return false
	}

	self.error(f"expected {exp_str}, found {found_str}{hint}")
	return false
}

// The name a declaration is called; a word the language keeps, or anything else, is
// reported and the declaration goes on unnamed.
fn var Parser.expect_name() UInt32 {
	found_kind := self.peek()
	if found_kind == TK_IDENT or found_kind == TK_FIXTURE {
		return self.intern_advance()
	}

	found_text := self.peek_word()
	self.error(
		f"expected a name, found {describe_token(found_kind, found_text)}{need_name_hint(found_kind, found_text)}"
	)
	return 0
}

fn Parser.compound_operator(kind UInt8) UInt8 {
	if kind == TK_PLUS_EQ { return TK_PLUS }
	if kind == TK_MINUS_EQ { return TK_MINUS }
	if kind == TK_STAR_EQ { return TK_STAR }
	if kind == TK_SLASH_EQ { return TK_SLASH }
	if kind == TK_PERCENT_EQ { return TK_PERCENT }

	return TK_INVALID
}

// Whether token `i` is the first thing on its line and sits in column 0.
fn Parser.starts_line_at_margin(i Int) Bool {
	if i >= self.tokens.length() { return false }

	at := self.tokens.starts[i].to_int()
	return at == 0 or self.source.view_bytes().get(at - 1) == 10
}

// The newline ending a broken statement's last continuation line: lines indented deeper
// than the statement belong to it, as in C's blanking of the offending statement.
fn Parser.skip_continuation_lines(start, newline Int) Int {
	if newline >= self.tokens.length() or self.tokens.kinds[newline] != TK_NEWLINE { return newline }

	lines := self.line_starts()
	indent := self.indent_of(
		lines,
		line_number(lines, self.tokens.starts[start].to_int()),
	)
	var end = newline

	while true {
		var next = end + 1
		while next < self.tokens.length() and self.tokens.kinds[next] == TK_NEWLINE { next += 1 }
		if next >= self.tokens.length() or self.tokens.kinds[next] == TK_EOF { break }

		line := line_number(lines, self.tokens.starts[next].to_int())
		if self.indent_of(lines, line) <= indent { break }

		var stop = next
		while (
			stop < self.tokens.length()
			and self.tokens.kinds[stop] != TK_NEWLINE
			and self.tokens.kinds[stop] != TK_EOF
		) { stop += 1 }
		if stop >= self.tokens.length() or self.tokens.kinds[stop] != TK_NEWLINE { break }

		end = stop
	}

	return end
}

// Where a broken statement ends: the first newline outside brackets at or after the
// error, or the `}` that closes the block, which is left for the block to consume.
// Brackets are counted from the statement's own first token, so a statement that spans
// lines is skipped whole.
fn var Parser.recover_statement(start Int) Void {
	var depth = 0
	var i = start
	limit := if self.panic_pos > start { self.panic_pos } else { start }

	while i < self.tokens.length() {
		k := self.tokens.kinds[i]
		if k == TK_EOF { break }

		if k == TK_LPAREN or k == TK_LBRACKET or k == TK_LBRACE {
			depth += 1
		} else if k == TK_RPAREN or k == TK_RBRACKET or k == TK_RBRACE {
			if depth == 0 and k == TK_RBRACE { break }

			if depth > 0 { depth -= 1 }
		} else if k == TK_NEWLINE and depth == 0 and i >= limit {
			break
		}

		i += 1
	}

	i = self.skip_continuation_lines(start, i)
	self.pos = if i > self.pos { i } else { self.pos }
	if self.pos == start and self.peek() != TK_RBRACE and self.peek() != TK_EOF {
		self.pos += 1
	}
	self.panicking = false
}

// Whether token `i` begins a top-level declaration: a declaration keyword, a function
// header (`fn name(`, `fn name[`, `fn Type.name`), a module constant (`NAME :=`,
// `NAME: Type`), or `opaque type`/`bench "name"`, in column 0.
fn Parser.starts_root_at(i Int) Bool {
	if not self.starts_line_at_margin(i) { return false }

	k := self.tokens.kinds[i]
	if (
		k == TK_IMPORT
		or k == TK_EXPORT
		or k == TK_EXTERN
		or k == TK_TYPE
		or k == TK_ENUM
		or k == TK_INTERFACE
		or k == TK_TEST
		or k == TK_FIXTURE
	) { return true }

	if k == TK_FN {
		next := self.kind_at(i + 1)
		after := self.kind_at(i + 2)
		return (
			next == TK_IDENT
			and (
				after == TK_LPAREN
				or after == TK_LBRACKET
				or after == TK_DOT
			)
		)
	}

	if k != TK_IDENT { return false }

	word := self.tok_text(i)
	next := self.kind_at(i + 1)
	if word == "opaque" { return next == TK_TYPE or next == TK_ENUM }
	if word == "bench" { return next == TK_STRING }

	return next == TK_COLON_EQ
}

fn Parser.kind_at(i Int) UInt8 {
	if i >= self.tokens.length() { return TK_EOF }
	return self.tokens.kinds[i]
}

// Skips a broken top-level declaration to where the next one starts: a column-0 line
// that begins a declaration, or any column-0 line once the brackets opened since the
// broken declaration began are closed. Indented lines before the first column-0 line
// belong to that line's declaration.
fn var Parser.recover_declaration(start Int) Void {
	var i = start + 1
	var depth = 0
	var first_seen = self.starts_line_at_margin(start)
	if (
		self.tokens.kinds[start] == TK_LPAREN
		or self.tokens.kinds[start] == TK_LBRACKET
		or self.tokens.kinds[start] == TK_LBRACE
	) {
		depth = 1
	}

	while i < self.tokens.length() {
		k := self.tokens.kinds[i]
		if k == TK_EOF { break }

		if self.starts_line_at_margin(i) {
			if not first_seen {
				first_seen = true
			} else if self.starts_root_at(i) or depth <= 0 {
				break
			}
		}

		if k == TK_LPAREN or k == TK_LBRACKET or k == TK_LBRACE {
			depth += 1
		} else if k == TK_RPAREN or k == TK_RBRACKET or k == TK_RBRACE {
			depth -= 1
		}

		i += 1
	}

	self.pos = i
	self.panicking = false
}

// Whether a token can begin the target of a binding: a name, `_`, or a destructuring
// bracket.
fn Parser.starts_binding_target(k UInt8) Bool {
	return (
		k == TK_IDENT
		or k == TK_UNDERSCORE
		or k == TK_LBRACKET
		or k == TK_LBRACE
		or k == TK_LPAREN
	)
}

fn is_mode_word(w String) Bool => w == "var" or w == "move" or w == "hold"

fn is_assign_op(k UInt8) Bool {
	return (
		k == TK_EQ
		or k == TK_PLUS_EQ
		or k == TK_MINUS_EQ
		or k == TK_STAR_EQ
		or k == TK_SLASH_EQ
		or k == TK_PERCENT_EQ
	)
}

fn assign_binop(k UInt8) UInt32 {
	if k == TK_PLUS_EQ { return BOP_ADD }
	if k == TK_MINUS_EQ { return BOP_SUB }
	if k == TK_STAR_EQ { return BOP_MUL }
	if k == TK_SLASH_EQ { return BOP_DIV }

	return BOP_MOD
}

// ---- Type Expressions ----

fn var Parser.parse_type() UInt32 {
	start := self.cur_span().start
	var base = self.parse_type_atom()

	// Union type `A | B | C` (only for type aliases, parsed if `|` follows)
	while self.peek() == TK_PIPE {
		self.pos += 1
		self.skip_newlines()

		rhs := self.parse_type_atom()
		ex := self.ast.push_extra(base)
		_r := self.ast.push_extra(rhs)
		base = self.ast.add_node(
			NK_TYPE_REF,
			0,
			ex,
			Span(self.file, start, self.cur_span().end),
		)
		self.ast.union_types.append(base)
	}

	return base
}

fn var Parser.parse_type_atom() UInt32 {
	start := self.cur_span().start
	var flags UInt32 = 0

	if self.peek() == TK_AMP {
		flags = 1
		self.pos += 1
	}

	var node = AST_NONE

	if self.peek() == TK_LPAREN {
		self.pos += 1
		node = self.parse_type()

		if self.peek() == TK_COMMA {
			self.error(
				"Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields to return several values, or use a List when the items share one type"
			)
			return AST_NONE
		}

		_rp := self.expect(TK_RPAREN, "`)`")
	} else if self.peek() == TK_FN {
		self.pos += 1

		_lp := self.expect(TK_LPAREN, "`(`")
		var ptypes = List[UInt32]()
		var pmodes = List[UInt32]()
		self.skip_newlines()

		while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
			var mode UInt32 = 0

			while self.peek() == TK_VAR or is_mode_word(self.peek_word()) {
				if self.peek() == TK_VAR { mode += 4 }
				if self.peek_word() == "move" { mode += 1 }
				if self.peek_word() == "hold" { mode += 2 }
				self.pos += 1
			}

			pmodes.append(mode)
			ptypes.append(self.parse_type_atom())
			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}
		}

		_rp := self.expect(TK_RPAREN, "`)`")
		ret := self.parse_type_atom()
		ex := self.ast.push_extra(ptypes.length().to_uint32() or 0)
		for pt in ptypes {
			_p := self.ast.push_extra(pt)
		}
		for pm in pmodes {
			_m := self.ast.push_extra(pm)
		}
		node = self.ast.add_node(
			NK_TYPE_FN,
			ex,
			ret,
			Span(self.file, start, self.cur_span().end),
		)
	} else if is_contextual_name(self.peek()) {
		node = self.parse_named_type(start, flags)
		if node == AST_NONE { return AST_NONE }
	} else {
		self.error("expected type")
		return AST_NONE
	}

	// Postfix `?` and `!` / `!ErrorType`
	while self.peek() == TK_QUESTION or self.peek() == TK_BANG {
		if self.peek() == TK_QUESTION {
			self.pos += 1

			ex := self.ast.push_extra(2)
			_a := self.ast.push_extra(node)
			node = self.ast.add_node(
				NK_TYPE_REF,
				0,
				ex,
				Span(self.file, start, self.cur_span().end),
			)
		} else {
			self.pos += 1

			var err_ty = AST_NONE

			// `!ErrorType` if immediately followed by a type name (not `{`, `=>`, `,`, `)`, `]`, newline).
			// Parse only the named type (no trailing `?`/`!`), so `Int!String?` is
			// `(Int!String)?`.
			if self.peek() == TK_IDENT and not is_mode_word(self.peek_word()) {
				w := self.peek_word()

				if not w.is_empty() {
					first := w.view_bytes().get(0)
					if first >= 65 and first <= 90 {
						err_ty = self.parse_named_type(self.cur_span().start, 0)
					}
				}
			}

			ex := self.ast.push_extra(3)
			_a := self.ast.push_extra(node)
			_e := self.ast.push_extra(err_ty)
			node = self.ast.add_node(
				NK_TYPE_REF,
				0,
				ex,
				Span(self.file, start, self.cur_span().end),
			)
		}
	}

	return node
}

fn var Parser.parse_named_type(start, flags UInt32) UInt32 {
	name_id := self.intern_advance()
	var targs = List[UInt32]()

	if self.peek() == TK_LBRACKET {
		if self.ast.strings.get(name_id) == "Callable" {
			self.error_at(
				self.cur_span(),
				"there is no Callable[...] type; a function type is written fn(Int) Int: parameter types in parentheses, then the result type",
			)
			return AST_NONE
		}

		self.pos += 1
		self.skip_newlines()

		while self.peek() != TK_RBRACKET and self.peek() != TK_EOF {
			targs.append(self.parse_type_atom())
			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}
		}

		_rb := self.expect(TK_RBRACKET, "`]`")
	}

	ex := self.ast.push_extra(flags)
	_c := self.ast.push_extra(targs.length().to_uint32() or 0)
	for ta in targs {
		_t := self.ast.push_extra(ta)
	}
	return self.ast.add_node(
		NK_TYPE_REF,
		name_id,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
}

// Whether a type node is one bare name (`T`, `Int`), not a written type such as
// `List[T]`, `fn(Int) T` or `T?`.
fn Parser.is_plain_type_name(node UInt32) Bool {
	if self.ast.tag(
		node
	) != NK_TYPE_REF or self.ast.lhs(
		node
	) == 0 { return false }

	ex := self.ast.rhs(node).to_int()
	return self.ast.extra[ex + 1] == 0
}

// The name ids a written type mentions, each once, so a receiver pattern can declare
// them as type parameters.
fn type_names(ast Ast, node UInt32, var out List[UInt32]) Void {
	if node == AST_NONE { return }

	if ast.tag(node) == NK_TYPE_FN {
		ex := ast.lhs(node).to_int()
		for k in 0..ast.extra[ex].to_int() {
			type_names(ast, ast.extra[ex + 1 + k], out)
		}
		type_names(ast, ast.rhs(node), out)
		return
	}

	if ast.tag(node) != NK_TYPE_REF { return }

	ex := ast.rhs(node).to_int()
	name := ast.lhs(node)

	if name == 0 {
		// `T?` and `T!E` wrap their inner type; a union holds two.
		kind := ast.extra[ex]
		if kind == 2 or kind == 3 { type_names(ast, ast.extra[ex + 1], out) }
		if kind == 3 { type_names(ast, ast.extra[ex + 2], out) }
		return
	}

	if not out.contains(name) { out.append(name) }
	for k in 0..ast.extra[ex + 1].to_int() {
		type_names(ast, ast.extra[ex + 2 + k], out)
	}
}

fn var Parser.parse_type_params() TypeParamList {
	var out = TypeParamList()
	if self.peek() != TK_LBRACKET { return out }

	self.pos += 1
	self.skip_newlines()

	while self.peek() != TK_RBRACKET and self.peek() != TK_EOF and not self.has_error() {
		var tname = ""

		if is_contextual_name(self.peek()) {
			tname = self.peek_word()
			out.names.append(self.intern_advance())
		}

		if self.peek() == TK_COLON and not tname.is_empty() {
			self.error_fix(
				self.cur_span(),
				f"a type parameter's bound follows its name without ':'; write {tname} Comparable",
				"",
			)
			return out
		}

		// Optional bounds `T Bound1 & Bound2`
		var bound_count UInt32 = 0

		if is_contextual_name(self.peek()) {
			out.bounds.append(self.parse_type_atom())
			bound_count += 1

			while self.peek() == TK_AMP {
				self.pos += 1
				out.bounds.append(self.parse_type_atom())
				bound_count += 1
			}
		}

		out.counts.append(bound_count)

		// Optional default type argument `T Bound = Default` or `T = Default`
		var default_node = AST_NONE

		if self.peek() == TK_EQ {
			self.pos += 1
			default_node = self.parse_type()
		}

		out.defaults.append(default_node)
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	_rb := self.expect(TK_RBRACKET, "`]`")
	return out
}

// ---- Declarations ----

fn var Parser.parse_import() UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `import`

	if self.peek() == TK_LBRACE {
		self.error(IMPORT_BRACES_MSG)
		return AST_NONE
	}

	var group_paths = List[UInt32]()
	var group_name_counts = List[UInt32]()
	var all_pairs = List[UInt32]()

	if self.peek() == TK_LPAREN {
		self.pos += 1
		self.skip_newlines()

		while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
			before := self.pos
			self.parse_import_clause(group_paths, group_name_counts, all_pairs)
			if self.pos == before { self.pos += 1 }
			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			}
		}

		_rp := self.expect(TK_RPAREN, "`)`")

		if self.peek_word() == "from" {
			self.pos += 1

			var trailing_path UInt32 = 0
			if self.peek() == TK_STRING {
				trailing_path = self.intern_string_advance()
			}

			var gi = 0

			while gi < group_paths.length() {
				if group_paths[gi] == 0 {
					group_paths[gi] = trailing_path
				}
				gi += 1
			}
		}
	} else {
		self.parse_import_clause(group_paths, group_name_counts, all_pairs)
	}

	ex := self.ast.push_extra(group_paths.length().to_uint32() or 0)
	var pair_cursor = 0

	for g in 0..group_paths.length() {
		_gp := self.ast.push_extra(group_paths[g])
		nc := group_name_counts[g]
		_gn := self.ast.push_extra(nc)

		for _k in 0..nc.to_int() {
			_orig := self.ast.push_extra(all_pairs[pair_cursor])
			_al := self.ast.push_extra(all_pairs[pair_cursor + 1])
			pair_cursor += 2
		}
	}

	return self.ast.add_node(
		NK_IMPORT_DECL,
		ex,
		group_paths.length().to_uint32() or 0,
		Span(self.file, start, self.cur_span().end),
	)
}

fn var Parser.intern_string_advance() UInt32 {
	idx := self.advance()
	raw := self.tok_text(idx)
	inner := if raw.length() >= 2 {
		raw.slice(1, raw.length() - 1)
	} else {
		raw
	}
	return self.ast.strings.intern(inner)
}

fn var Parser.parse_import_clause(
	var group_paths,
	group_name_counts,
	all_pairs List[UInt32],
) Void {
	var count UInt32 = 0

	while (
		self.peek_word() != "from"
		and self.peek() != TK_EOF
		and self.peek() != TK_RPAREN
	) {
		var orig UInt32 = 0
		var alias UInt32 = 0

		if is_contextual_name(self.peek()) {
			orig = self.intern_advance()
			alias = orig
		} else {
			_name := self.expect_name()
			return
		}

		if self.peek() == TK_IDENT and self.peek_word() == "as" {
			self.pos += 1
			if is_contextual_name(self.peek()) {
				alias = self.intern_advance()
			}
		}

		if orig != 0 {
			all_pairs.append(orig)
			all_pairs.append(alias)
			count += 1
		}

		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	var path_id UInt32 = 0

	if self.peek_word() == "from" {
		self.pos += 1
		if self.peek() == TK_STRING {
			path_id = self.intern_string_advance()
		}
	}

	if count > 0 or path_id != 0 {
		group_paths.append(path_id)
		group_name_counts.append(count)
	}
}

fn var Parser.parse_param_group(
	var pnames,
	ptypes,
	ptype_nodes,
	pvar_flags,
	pdefaults,
	pmodes,
	pstarts List[UInt32],
	defaults Bool = true,
) Void {
	var is_var = false
	var mode UInt32 = 0

	while self.peek() == TK_VAR or is_mode_word(self.peek_word()) {
		if self.peek() == TK_VAR { is_var = true }
		if self.peek_word() == "move" { mode += 1 }
		if self.peek_word() == "hold" { mode += 2 }
		self.pos += 1
	}

	var names = List[UInt32]()
	var starts = List[UInt32]()
	var last_name_idx = self.pos

	if self.peek() == TK_SELF {
		_reserved := self.expect_name()
		return
	}

	if is_contextual_name(self.peek()) {
		last_name_idx = self.pos
		starts.append(self.cur_span().start)
		names.append(self.intern_advance())
	} else {
		_nm := self.expect(TK_IDENT, "parameter name")
		return
	}

	while self.peek() == TK_COMMA {
		if self.peek_at(1) == TK_RPAREN { break }

		saved_c := self.pos
		self.pos += 1
		self.skip_newlines()

		if (
			is_contextual_name(self.peek())
			and (
				self.peek_at(1) == TK_COMMA
				or is_contextual_name(self.peek_at(1))
				or self.peek_at(1) == TK_LPAREN
				or self.peek_at(1) == TK_FN
				or self.peek_at(1) == TK_AMP
			)
		) {
			last_name_idx = self.pos
			starts.append(self.cur_span().start)
			names.append(self.intern_advance())
		} else {
			self.pos = saved_c
			break
		}
	}

	last_name := self.tok_text(last_name_idx)

	if self.peek() == TK_COLON {
		self.error_fix(
			self.cur_span(),
			f"remove the ':' between '{last_name}' and its type; write {last_name} Type",
			"",
		)
		return
	}

	if self.peek() == TK_VAR {
		self.error(
			f"'var' goes before the parameter name, not its type; write var {last_name} Type"
		)
		return
	}

	if self.peek() == TK_COMMA or self.peek() == TK_RPAREN {
		b0 := if not last_name.is_empty() {
			last_name.view_bytes().get(0)
		} else {
			0
		}

		if b0 >= 65 and b0 <= 90 {
			self.error_at(
				self.tok_span(last_name_idx),
				f"'{last_name}' looks like a type with no name; every parameter is written name Type, e.g. value {last_name}",
			)
		} else {
			self.error_at(
				self.tok_span(last_name_idx),
				f"parameter '{last_name}' has no type; every parameter is written name Type, e.g. {last_name} Int",
			)
		}

		return
	}

	next := self.peek()

	if not (
		next == TK_IDENT
		or next == TK_FN
		or next == TK_LPAREN
		or next == TK_AMP
		or is_contextual_name(next)
	) {
		self.error(
			f"expected the type of '{last_name}' after its name, e.g. {last_name} Int"
		)
		return
	}

	ty_start := self.pos
	ty_node := self.parse_type_atom()
	ty_name := if ty_start < self.tokens.length() {
		self.tok_text(ty_start)
	} else {
		""
	}
	ty_id := self.ast.strings.intern(ty_name)
	var def_node = AST_NONE

	if self.peek() == TK_EQ {
		if not defaults { self.error(NO_DEFAULT_MSG) }
		self.pos += 1
		self.paren_depth += 1
		def_node = self.parse_expr(1)
		self.paren_depth -= 1
	}

	var_flag UInt32 := if is_var { 1 } else { 0 }
	pstarts.extend(starts)

	for n in names {
		pnames.append(n)
		ptypes.append(ty_id)
		ptype_nodes.append(ty_node)
		pvar_flags.append(var_flag)
		pdefaults.append(def_node)
		pmodes.append(mode)
	}
}

fn var Parser.parse_fn(exported, is_extern Bool) UInt32 {
	start := self.cur_span().start
	_fn_tok := self.advance()
	var recv_var = false
	var recv_var_sp = self.cur_span()
	var recv_move = false
	var recv_hold = false

	while (
		(self.peek() == TK_VAR or is_mode_word(self.peek_word()))
		and is_contextual_name(self.peek_at(1))
	) {
		if self.peek() == TK_VAR {
			recv_var = true
			recv_var_sp = self.cur_span()
		}

		if self.peek_word() == "move" { recv_move = true }
		if self.peek_word() == "hold" { recv_hold = true }
		self.pos += 1
	}

	if not is_contextual_name(self.peek()) {
		_nm := self.expect(TK_IDENT, "function name")
		return AST_NONE
	}

	name_sp := self.cur_span()
	var name_id = self.intern_advance()
	var recv_id UInt32 = 0
	var fn_tparams = TypeParamList()
	var recv_nodes = List[UInt32]()

	if self.peek() == TK_LBRACKET {
		saved := self.pos
		self.pos += 1
		self.skip_newlines()

		var rtps = TypeParamList()
		var rnodes = List[UInt32]()
		var has_pattern = false

		while self.peek() != TK_RBRACKET and self.peek() != TK_EOF {
			t_node := self.parse_type()
			rnodes.append(t_node)

			if t_node != AST_NONE and not self.is_plain_type_name(t_node) {
				// A receiver argument that is not one name: its names are the method's
				// type parameters, matched against the receiver's actual arguments.
				has_pattern = true

				var seen = List[UInt32]()
				type_names(self.ast, t_node, seen)

				for nm in seen {
					if rtps.names.contains(nm) { continue }

					rtps.names.append(nm)
					rtps.defaults.append(AST_NONE)
					rtps.counts.append(0)
				}
			} else if (
				t_node != AST_NONE
				and self.ast.tag(t_node) == NK_TYPE_REF
				and self.ast.lhs(t_node) != 0
			) {
				rtps.names.append(self.ast.lhs(t_node))
				rtps.defaults.append(AST_NONE)

				var bound_count UInt32 = 0

				if is_contextual_name(self.peek()) {
					rtps.bounds.append(self.parse_type())
					bound_count += 1

					while self.peek() == TK_AMP {
						self.pos += 1
						rtps.bounds.append(self.parse_type())
						bound_count += 1
					}
				}

				rtps.counts.append(bound_count)
			} else if is_contextual_name(self.peek()) {
				_b := self.parse_type()

				while self.peek() == TK_AMP {
					self.pos += 1

					_b2 := self.parse_type()
				}
			}

			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}
		}

		if self.peek() == TK_RBRACKET { self.pos += 1 }

		if self.peek() != TK_DOT {
			self.pos = saved
		} else {
			fn_tparams = rtps
			if has_pattern { recv_nodes = rnodes }
		}
	}

	if self.peek() == TK_DOT {
		recv_id = name_id
		self.pos += 1
		if is_contextual_name(self.peek()) {
			name_id = self.intern_advance()
		}
	}

	self.fn_is_method = recv_id != 0
	if recv_var and not self.fn_is_method {
		self.error_at(
			recv_var_sp,
			"'fn var' marks a method that changes its receiver, as in 'fn var Counter.add(n Int) Void { ... }'; a free function takes 'var' on the parameter instead: 'fn add(var counter Counter, n Int) Void { ... }'",
		)
	}

	recv_tparam_count := fn_tparams.names.length().to_uint32() or 0
	own_tparams := self.parse_type_params()
	fn_tparams.names.extend(own_tparams.names)
	fn_tparams.counts.extend(own_tparams.counts)
	fn_tparams.bounds.extend(own_tparams.bounds)
	fn_tparams.defaults.extend(own_tparams.defaults)
	if not self.expect(TK_LPAREN, "`(`") { return AST_NONE }

	var pnames = List[UInt32]()
	var ptypes = List[UInt32]()
	var ptype_nodes = List[UInt32]()
	var pvar_flags = List[UInt32]()
	var pdefaults = List[UInt32]()
	var pmodes = List[UInt32]()
	var pstarts = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
		self.parse_param_group(
			pnames,
			ptypes,
			ptype_nodes,
			pvar_flags,
			pdefaults,
			pmodes,
			pstarts,
		)
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	if not self.expect(
		TK_RPAREN,
		"`)`",
	) { return AST_NONE }
	if self.has_error() { return AST_NONE }

	rk := self.peek()

	if rk == TK_THIN_ARROW {
		self.error_fix(
			self.cur_span(),
			"result types follow the parameter list without an arrow; remove '->', e.g. fn f() Void { ... }",
			"",
		)
		return AST_NONE
	}

	if rk == TK_COLON or rk == TK_ARROW or rk == TK_NEWLINE or rk == TK_LBRACE {
		self.error(
			"every fn declares its result type after the parameter list, e.g. fn f() Void { ... } (Void when it returns nothing)"
		)
		return AST_NONE
	}

	ret_tok := self.pos
	ret_node := self.parse_type_atom()
	ret_name := if ret_tok < self.tokens.length() {
		self.tok_text(ret_tok)
	} else {
		"Void"
	}
	ret_id := self.ast.strings.intern(ret_name)
	var body = AST_NONE
	var is_bodiless = false

	if not is_extern {
		if self.peek() == TK_ARROW {
			arrow_span := self.cur_span()
			self.pos += 1

			nxt := self.peek()
			is_stmt := (
				nxt == TK_VAR
				or nxt == TK_VOID
				or (
					(nxt == TK_IDENT or nxt == TK_UNDERSCORE)
					and (
						self.peek_at(1) == TK_COLON_EQ
						or self.peek_at(1) == TK_EQ
					)
				)
			)

			if is_stmt {
				snode := self.parse_stmt()
				ex := self.ast.push_extra(snode)
				body = self.ast.add_node(NK_BLOCK, ex, 1, arrow_span)
			} else {
				var expr = AST_NONE
				var ret_span = arrow_span.clone()

				if nxt == TK_RETURN {
					ret_span = self.cur_span()
					self.pos += 1

					after := self.peek()
					if after != TK_NEWLINE and after != TK_EOF and after != TK_RBRACE {
						expr = self.parse_expr(1)
					}
				} else {
					expr = self.parse_expr(1)

					if (
						self.peek() != TK_NEWLINE
						and self.peek() != TK_EOF
						and self.peek() != TK_RBRACE
					) {
						found := describe_token(self.peek(), self.peek_word())
						hint := end_hint(false, "", self.peek(), self.peek_word())
						self.error_at(
							self.cur_span(),
							f"expected end of expression, found {found}; '=>' takes one expression; for more statements, write the body in braces{hint}",
						)
					}
				}

				rnode := self.ast.add_node(NK_RETURN, expr, 0, ret_span)
				ex := self.ast.push_extra(rnode)
				body = self.ast.add_node(NK_BLOCK, ex, 1, arrow_span)
			}
		} else {
			self.ellipsis_body = false
			body = self.parse_block()
			is_bodiless = self.ellipsis_body
		}
	}

	flags_int := (
		(if exported { 1 } else { 0 })
		+ (if is_extern { 2 } else { 0 })
		+ (if recv_var { 4 } else { 0 })
		+ (if recv_move { 8 } else { 0 })
		+ (if recv_hold { 16 } else { 0 })
		+ (if is_bodiless { 32 } else { 0 })
	)
	flags := flags_int.to_uint32() or 0
	extra_idx := self.ast.push_extra(ret_id)
	_f := self.ast.push_extra(flags)
	_pc := self.ast.push_extra(pnames.length().to_uint32() or 0)

	for i in 0..pnames.length() {
		_a := self.ast.push_extra(pnames[i])
		_b := self.ast.push_extra(ptypes[i])
	}

	_bd := self.ast.push_extra(body)
	_rv := self.ast.push_extra(recv_id)
	_rn := self.ast.push_extra(ret_node)
	for ptn in ptype_nodes {
		_pt := self.ast.push_extra(ptn)
	}
	for pv in pvar_flags {
		_pv := self.ast.push_extra(pv)
	}
	for pd in pdefaults {
		_pd := self.ast.push_extra(pd)
	}
	for pm in pmodes {
		_pm := self.ast.push_extra(pm)
	}
	for pst in pstarts {
		_ps := self.ast.push_extra(pst)
	}

	decl_id := self.ast.add_node(
		NK_FN_DECL,
		name_id,
		extra_idx,
		Span(self.file, start, self.cur_span().end),
	)
	self.ast.add_type_params(decl_id, fn_tparams)
	self.ast.name_spans[decl_id] = name_sp

	if recv_tparam_count > 0 {
		self.ast.receiver_decls.append(decl_id)
		self.ast.receiver_param_counts.append(recv_tparam_count)
	}

	if not recv_nodes.is_empty() {
		self.ast.receiver_arg_decls.append(decl_id)
		self.ast.receiver_arg_nodes.append(recv_nodes)
	}

	return decl_id
}

// `[T, U]` for a declaration's type parameters, or nothing.
fn Parser.type_param_suffix(tparams TypeParamList) String {
	if tparams.names.is_empty() { return "" }

	names := tparams.names.map(id => self.ast.strings.get(id).clone())
	return "[" + names.join(", ") + "]"
}

fn var Parser.parse_type_decl(exported, is_extern Bool) UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `type`

	name_id := self.expect_name()
	tparams := self.parse_type_params()

	if is_extern and self.peek() != TK_LBRACE {
		flags UInt32 := if exported { 1 } else { 0 }
		extern_id := self.ast.add_node(
			NK_EXTERN_TYPE,
			name_id,
			flags,
			Span(self.file, start, self.cur_span().end),
		)
		self.ast.add_type_params(extern_id, tparams)
		return extern_id
	}

	if self.peek() == TK_EQ {
		self.pos += 1

		rhs := self.parse_type()
		alias_id := self.ast.add_node(
			NK_TYPE_ALIAS,
			name_id,
			rhs,
			Span(self.file, start, self.cur_span().end),
		)
		self.ast.add_type_params(alias_id, tparams)
		if exported { self.ast.exported_aliases.append(alias_id) }
		return alias_id
	}

	var fnames = List[UInt32]()
	var ftypes = List[UInt32]()
	var fdefs = List[UInt32]()
	var fstarts = List[UInt32]()

	if not is_extern and self.peek() != TK_LBRACE {
		_lb := self.expect(TK_LBRACE, "`{`")
		return AST_NONE
	}

	if self.peek() == TK_LBRACE {
		self.pos += 1
		self.skip_newlines()

		while (
			self.peek() != TK_RBRACE
			and self.peek() != TK_EOF
			and not self.has_error()
		) {
			if self.peek() == TK_ELLIPSIS {
				self.pos += 1
				self.skip_newlines()
				continue
			}

			if self.peek() == TK_FN {
				tname := self.ast.strings.get(name_id).clone()
				shown := tname + self.type_param_suffix(tparams)
				self.error(
					f"a type declares only fields; write its methods after it as 'fn {shown}.name(...)'"
				)
				return AST_NONE
			}

			before := self.pos
			var group = List[UInt32]()
			var group_starts = List[UInt32]()
			var last_fname = ""

			if is_contextual_name(self.peek()) {
				last_fname = self.peek_word()
				group_starts.append(self.cur_span().start)
				group.append(self.intern_advance())
			}

			while self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()

				if is_contextual_name(self.peek()) {
					last_fname = self.peek_word()
					group_starts.append(self.cur_span().start)
					group.append(self.intern_advance())
				}
			}

			if self.peek() == TK_COLON and not last_fname.is_empty() {
				self.error_fix(
					self.cur_span(),
					f"remove the ':' between '{last_fname}' and its type; write {last_fname} Type",
					"",
				)
				return AST_NONE
			}

			ft := self.parse_type_atom()
			var def_expr = AST_NONE

			if self.peek() == TK_EQ {
				self.pos += 1
				def_expr = self.parse_expr(1)
			}

			fstarts.extend(group_starts)

			for fn_id in group {
				fnames.append(fn_id)
				ftypes.append(ft)
				fdefs.append(def_expr)
			}

			self.skip_newlines()
			if self.pos == before { self.pos += 1 }
		}

		_rb := self.expect(TK_RBRACE, "`}`")
	}

	flags UInt32 := if exported { 1 } else { 0 }
	ex := self.ast.push_extra(flags)
	_fc := self.ast.push_extra(fnames.length().to_uint32() or 0)

	for i in 0..fnames.length() {
		_fn := self.ast.push_extra(fnames[i])
		_ft := self.ast.push_extra(ftypes[i])
		_fd := self.ast.push_extra(fdefs[i])
	}

	// Source offset of each field name.
	for fs in fstarts {
		_fo := self.ast.push_extra(fs)
	}

	decl_id := self.ast.add_node(
		NK_TYPE_DECL,
		name_id,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
	self.ast.add_type_params(decl_id, tparams)
	return decl_id
}

fn var Parser.parse_enum_decl(exported Bool) UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `enum`

	name_id := self.expect_name()
	tparams := self.parse_type_params()
	var cnames = List[UInt32]()
	var ccounts = List[UInt32]()
	var cfields = List[UInt32]()
	var cstarts = List[UInt32]()
	var cfield_starts = List[UInt32]()

	if not is_contextual_name(self.peek()) and name_id == 0 {
		_nm := self.expect(TK_IDENT, "enum name")
		return AST_NONE
	}

	if self.peek() != TK_LBRACE {
		_lb := self.expect(TK_LBRACE, "`{`")
		return AST_NONE
	}

	if self.peek() == TK_LBRACE {
		self.pos += 1
		self.skip_newlines()
		if self.peek() == TK_ELLIPSIS {
			self.error(ENUM_ELLIPSIS_MSG)
		}
		if self.peek() == TK_RBRACE { self.error(ENUM_EMPTY_MSG) }

		while (
			self.peek() != TK_RBRACE
			and self.peek() != TK_EOF
			and not self.has_error()
		) {
			before := self.pos
			var cname UInt32 = 0
			cstart := self.cur_span().start
			if is_contextual_name(self.peek()) { cname = self.intern_advance() }

			var pn = List[UInt32]()
			var pt = List[UInt32]()
			var ptn = List[UInt32]()
			var pv = List[UInt32]()
			var pd = List[UInt32]()
			var pm = List[UInt32]()
			var ps = List[UInt32]()

			if self.peek() == TK_LPAREN {
				self.pos += 1
				self.skip_newlines()

				while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
					pbefore := self.pos
					self.parse_param_group(pn, pt, ptn, pv, pd, pm, ps, false)
					self.skip_newlines()

					if self.peek() == TK_COMMA {
						self.pos += 1
						self.skip_newlines()
					} else {
						break
					}

					if self.pos == pbefore { self.pos += 1 }
				}

				_rp := self.expect(TK_RPAREN, "`)`")
			}

			if self.peek() == TK_COLON {
				self.error(ENUM_BODY_MSG)
			}
			if self.peek() == TK_EQ { self.error(ENUM_DEFAULT_MSG) }

			if cname != 0 {
				cnames.append(cname)
				ccounts.append(pn.length().to_uint32() or 0)

				for i in 0..pn.length() {
					cfields.append(pn[i])
					cfields.append(ptn[i])
					cfield_starts.append(ps[i])
				}

				cstarts.append(cstart)
			}

			self.skip_newlines()
			if self.pos == before { self.pos += 1 }
		}

		_rb := self.expect(TK_RBRACE, "`}`")
	}

	flags UInt32 := if exported { 1 } else { 0 }
	ex := self.ast.push_extra(flags)
	_cc := self.ast.push_extra(cnames.length().to_uint32() or 0)
	var cursor = 0

	for i in 0..cnames.length() {
		_cn := self.ast.push_extra(cnames[i])
		cnt := ccounts[i]
		_cnt := self.ast.push_extra(cnt)

		for _j in 0..cnt.to_int() {
			_p := self.ast.push_extra(cfields[cursor])
			_t := self.ast.push_extra(cfields[cursor + 1])
			cursor += 2
		}
	}

	// Source offsets: per case its own, then those of its fields.
	var scursor = 0

	for i in 0..cnames.length() {
		_cs := self.ast.push_extra(cstarts[i])

		for _j in 0..ccounts[i].to_int() {
			_fs := self.ast.push_extra(cfield_starts[scursor])
			scursor += 1
		}
	}

	decl_id := self.ast.add_node(
		NK_ENUM_DECL,
		name_id,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
	self.ast.add_type_params(decl_id, tparams)
	return decl_id
}

fn var Parser.parse_interface_decl(exported Bool) UInt32 {
	start := self.cur_span().start
	interface_tok := self.pos
	var marker = false
	self.pos += 1  // `interface`

	name_id := self.expect_name()
	tparams := self.parse_type_params()
	var methods = List[UInt32]()

	if self.peek() == TK_LBRACE {
		self.pos += 1
		self.skip_newlines()

		while self.peek() != TK_RBRACE and self.peek() != TK_EOF {
			method_start := self.cur_span().start
			var method_mode UInt32 = 0

			while self.peek() == TK_VAR or is_mode_word(self.peek_word()) {
				if self.peek() == TK_VAR { method_mode = 4 }
				if self.peek_word() == "move" { method_mode = 8 }
				self.pos += 1
			}

			if self.peek() == TK_FN {
				m := self.parse_fn(false, true)

				if self.peek() == TK_LBRACE or self.peek() == TK_ARROW {
					mname := self.ast.strings.get(self.ast.lhs(m)).clone()
					iname := self.ast.strings.get(name_id).clone()
					self.error(
						f"an interface operation has no body; write it in each type's method, or as a function that takes the interface, e.g. fn {mname}(value {iname}) ... \{ ... \}"
					)
					return AST_NONE
				}

				if m != AST_NONE {
					methods.append(m)
					self.ast.iface_method_decls.append(m)
					self.ast.iface_method_modes.append(method_mode)
					self.ast.iface_method_starts.append(method_start)
				}
			} else if self.peek() == TK_ELLIPSIS {
				self.pos += 1
				marker = true
			} else {
				self.error(INTERFACE_MEMBER_MSG)
				return AST_NONE
			}

			self.skip_newlines()
		}

		_rb := self.expect(TK_RBRACE, "`}`")
	}

	if methods.is_empty() and not marker and not self.has_error() {
		self.error_at(self.tok_span(interface_tok), INTERFACE_EMPTY_MSG)
		return AST_NONE
	}

	flags UInt32 := if exported { 1 } else { 0 }
	ex := self.ast.push_extra(flags)
	_mc := self.ast.push_extra(methods.length().to_uint32() or 0)
	for m in methods {
		_mp := self.ast.push_extra(m)
	}

	decl_id := self.ast.add_node(
		NK_INTERFACE_DECL,
		name_id,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
	self.ast.add_type_params(decl_id, tparams)
	return decl_id
}

PER_MSG String := "'per' takes a positive whole number of operations, e.g. bench \"sums a list\" per 1000:"

fn var Parser.parse_test_decl() UInt32 {
	start := self.cur_span().start
	bench := self.peek() == TK_IDENT
	self.pos += 1  // `test` or `bench` or `fixture`

	var name_id UInt32 = 0

	if self.peek() == TK_STRING or is_contextual_name(self.peek()) {
		name_id = self.intern_advance()
	} else if self.peek() != TK_LBRACE and self.peek() != TK_LPAREN {
		_name := self.expect(TK_STRING, "text in double quotes")
	}

	// Optional `fixture` params `fixture name(x Int) Type { ... }`
	if self.peek() == TK_LPAREN {
		self.pos += 1
		self.skip_newlines()

		var pn = List[UInt32]()
		var pt = List[UInt32]()
		var ptn = List[UInt32]()
		var pv = List[UInt32]()
		var pd = List[UInt32]()
		var pm = List[UInt32]()
		var ps = List[UInt32]()

		while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
			self.parse_param_group(pn, pt, ptn, pv, pd, pm, ps)
			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}
		}

		_rp := self.expect(TK_RPAREN, "`)`")
		if self.peek() != TK_LBRACE {
			_rt := self.parse_type_atom()
		}
	}

	var per = 1

	if bench and self.peek() == TK_IDENT and self.peek_word() == "per" {
		self.pos += 1

		count_span := self.cur_span()

		if self.peek() != TK_INT {
			self.error_at(count_span, PER_MSG.clone())
			return AST_NONE
		}

		given := parse_int_literal(self.tok_text(self.pos).replace("_", ""))
		self.pos += 1

		if given < 1 {
			self.error_at(count_span, PER_MSG.clone())
			return AST_NONE
		}

		per = given
	}

	self.bench_next = bench

	body := self.parse_block()
	self.bench_next = false

	decl := self.ast.add_node(
		NK_TEST_DECL,
		name_id,
		body,
		Span(self.file, start, self.cur_span().end),
	)

	if bench {
		per_at := self.ast.add_int(per)
		self.ast.bench_decls.append(decl)
		self.ast.bench_per.append(per_at)
	}

	return decl
}

fn var Parser.parse_const_decl(exported Bool) UInt32 {
	start := self.cur_span().start
	cname := self.peek_word()
	name_id := self.intern_advance()

	if self.peek() == TK_COLON {
		self.error_fix(
			self.cur_span(),
			f"remove the ':' between '{cname}' and its type; write {cname} Type",
			"",
		)
		return AST_NONE
	}

	var ty_node = AST_NONE
	if self.peek() != TK_COLON_EQ and self.peek() != TK_EQ {
		ty_node = self.parse_type_atom()
	}

	if self.peek() == TK_EQ {
		self.error_fix(
			self.cur_span(),
			"an immutable binding uses ':=' after its type: write 'x Type := value'; '=' binds only after 'var'",
			":=",
		)
		return AST_NONE
	}

	_ce := self.expect(TK_COLON_EQ, "`:=`")
	init := self.parse_expr(1)
	flags UInt32 := if exported { 1 } else { 0 }
	ex := self.ast.push_extra(flags)
	_t := self.ast.push_extra(ty_node)
	_i := self.ast.push_extra(init)
	return self.ast.add_node(
		NK_CONST_DECL,
		name_id,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
}

// ---- Blocks & Statements ----

fn var Parser.parse_block() UInt32 {
	return self.parse_block_in(false)
}

// `value` lets the statements in the block stand as bare values.
fn var Parser.parse_block_in(value Bool) UInt32 {
	outer := self.value_ok
	self.value_ok = value

	node := self.parse_block_body()
	self.value_ok = outer
	return node
}

fn var Parser.parse_block_body() UInt32 {
	start := self.cur_span().start
	outer_bench := self.bench_body
	self.bench_body = self.bench_next
	self.bench_next = false

	node := self.parse_block_statements(start)
	self.bench_body = outer_bench
	return node
}

fn var Parser.parse_block_statements(start UInt32) UInt32 {
	if not self.expect(TK_LBRACE, "`{`") { return AST_NONE }

	prev_nb := self.no_brace
	self.no_brace = false

	var stmts = List[UInt32]()
	var is_stub = false
	diag_count := self.ast.diags.length()
	self.skip_newlines()

	// Bodiless stdlib stub `{ ... }`
	if self.peek() == TK_ELLIPSIS {
		is_stub = true
		self.pos += 1
		self.skip_newlines()
	} else {
		var failed = false

		while (
			self.peek() != TK_RBRACE
			and self.peek() != TK_EOF
			and not self.has_error()
		) {
			before := self.pos
			self.tainted = false

			stmt := self.parse_stmt()
			self.end_statement()

			if self.panicking and self.peek() != TK_EOF {
				self.recover_statement(before)
				failed = true
			} else if self.pos == before {
				self.pos += 1
			}

			if self.tainted { failed = true }
			if stmt != AST_NONE { stmts.append(stmt) }
			self.skip_newlines()
		}

		self.tainted = failed or self.tainted
	}

	rbrace_span := self.cur_span()
	end := rbrace_span.end
	_rb := self.expect(TK_RBRACE, "`}`")
	self.no_brace = prev_nb

	if (
		not is_stub
		and stmts.is_empty()
		and not self.has_error()
		and self.ast.diags.length() == diag_count
	) {
		self.error_at(rbrace_span, EMPTY_BLOCK_MSG)
		return AST_NONE
	}

	self.ellipsis_body = is_stub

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

type DestructItem {
	field_id, bind_id UInt32
	index Int
	is_list Bool
	span Span
	nested List[DestructItem] = []
}

fn var Parser.parse_destruct_pattern(open_k UInt8) List[DestructItem] {
	close_k := if open_k == TK_LBRACKET {
		TK_RBRACKET
	} else if open_k == TK_LPAREN {
		TK_RPAREN
	} else {
		TK_RBRACE
	}
	is_list := open_k == TK_LBRACKET or open_k == TK_LPAREN
	self.pos += 1
	self.skip_newlines()

	var items = List[DestructItem]()
	var idx = 0

	while self.peek() != close_k and self.peek() != TK_EOF {
		before := self.pos

		if self.peek() == TK_ELLIPSIS {
			self.pos += 1
			if is_contextual_name(self.peek()) or self.peek() == TK_UNDERSCORE {
				self.pos += 1
			}
		} else if (
			self.peek() == TK_LBRACKET
			or self.peek() == TK_LBRACE
			or self.peek() == TK_LPAREN
		) {
			sp := self.cur_span()
			nk := self.peek()
			sub := self.parse_destruct_pattern(nk)
			items.append(DestructItem(0, 0, idx, is_list, sp, nested: sub))
		} else if self.peek() == TK_UNDERSCORE {
			sp := self.cur_span()
			self.pos += 1
			if is_list {
				items.append(DestructItem(0, 0, idx, true, sp))
			}
		} else if is_contextual_name(self.peek()) {
			first_sp := self.cur_span()
			first_id := self.intern_advance()

			if not is_list and self.peek() == TK_COLON {
				self.pos += 1

				if self.peek() == TK_UNDERSCORE {
					self.pos += 1
				} else if is_contextual_name(self.peek()) {
					bind_sp := self.cur_span()
					bind_id := self.intern_advance()
					items.append(DestructItem(first_id, bind_id, idx, false, bind_sp))
				} else if (
					self.peek() == TK_LBRACKET
					or self.peek() == TK_LBRACE
					or self.peek() == TK_LPAREN
				) {
					nk := self.peek()
					sub := self.parse_destruct_pattern(nk)
					items.append(
						DestructItem(
							first_id,
							0,
							idx,
							false,
							first_sp,
							nested: sub,
						)
					)
				}
			} else {
				items.append(DestructItem(first_id, first_id, idx, is_list, first_sp))
			}
		}

		idx += 1
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}

		if self.pos == before { self.pos += 1 }
	}

	if self.peek() == close_k { self.pos += 1 }
	return items
}

fn var Parser.emit_destruct_stmts(
	tmp_id UInt32,
	items List[DestructItem],
	bind_tag UInt8,
	move span Span,
	use_item_span Bool = true,
) List[UInt32] {
	var stmts = List[UInt32]()

	for item in items {
		if item.bind_id == 0 and not item.is_list and item.nested.is_empty() { continue }

		tmp_ref := self.ast.add_node(NK_IDENT, tmp_id, 0, span.clone())
		var rhs UInt32 = AST_NONE

		if item.is_list {
			int_idx := self.ast.add_int(item.index)
			idx_node := self.ast.add_node(NK_INT_LIT, int_idx, 0, span.clone())
			rhs = self.ast.add_node(NK_INDEX, tmp_ref, idx_node, span.clone())
		} else {
			rhs = self.ast.add_node(NK_MEMBER, tmp_ref, item.field_id, span.clone())
		}

		bind_sp := if use_item_span { item.span.clone() } else { span.clone() }

		if not item.nested.is_empty() {
			sub_blk := self.desugar_destruct_block(item.nested, rhs, bind_tag, bind_sp)
			stmts.append(sub_blk)
			continue
		}

		bind_id := if item.bind_id == 0 {
			self.ast.strings.intern("_")
		} else {
			item.bind_id
		}
		stmts.append(self.ast.add_node(bind_tag, bind_id, rhs, bind_sp))
	}

	return stmts
}

fn var Parser.desugar_destruct_block(
	items List[DestructItem],
	init UInt32,
	bind_tag UInt8,
	move span Span,
) UInt32 {
	tmp_id := self.ast.strings.intern(f"__ds_{self.ast.tags.length()}")
	tmp_def := self.ast.add_node(NK_LET, tmp_id, init, span.clone())
	var stmts = [tmp_def]
	stmts.extend(self.emit_destruct_stmts(tmp_id, items, bind_tag, span.clone()))

	ex := self.ast.extra.length().to_uint32() or 0
	for s in stmts { _p := self.ast.push_extra(s) }
	return self.ast.add_node(NK_BLOCK, ex, stmts.length().to_uint32() or 0, span)
}

// Reports what follows a statement on its line: a statement ends at the end of its
// line, at a `}`, or after a block's closing brace.
fn var Parser.end_statement() Void {
	if self.has_error() or self.panicking { return }

	k := self.peek()
	if k == TK_NEWLINE or k == TK_RBRACE or k == TK_EOF { return }
	if self.pos > 0 and self.tokens.kinds[self.pos - 1] == TK_RBRACE { return }

	// `void` is a statement of its own; the expression it drops follows as the next.
	if self.pos > 0 and self.tokens.kinds[self.pos - 1] == TK_VOID { return }

	if k == TK_THIN_ARROW {
		self.error("there is no '->'; a closure is written x => x + 1")
		return
	}

	before := if self.pos > 0 {
		self.tok_text(self.pos - 1)
	} else {
		""
	}
	found := describe_token(k, self.peek_word())
	self.error(
		f"expected end of statement, found {found}{end_hint(self.pos > 0 and self.tokens.kinds[self.pos - 1] == TK_QUESTION, before, k, self.peek_word())}"
	)
}

fn var Parser.parse_stmt() UInt32 {
	k := self.peek()
	start := self.cur_span().start
	self.stmt_pos = self.pos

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

	if k == TK_BREAK {
		self.pos += 1
		return self.ast.add_node(
			NK_BREAK,
			0,
			0,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_CONTINUE {
		self.pos += 1
		return self.ast.add_node(
			NK_CONTINUE,
			0,
			0,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_LBRACKET or k == TK_LBRACE {
		saved := self.pos
		items := self.parse_destruct_pattern(k)

		if self.peek() == TK_COLON_EQ or self.peek() == TK_EQ {
			bind_tag := if self.peek() == TK_EQ { NK_ASSIGN } else { NK_LET }
			self.pos += 1

			init := self.parse_expr(1)
			return self.desugar_destruct_block(
				items,
				init,
				bind_tag,
				Span(self.file, start, self.cur_span().end),
			)
		}

		self.pos = saved
	}

	if k == TK_VOID {
		self.pos += 1
		return self.ast.add_node(
			NK_VOID_STMT,
			AST_NONE,
			0,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_FN and self.peek_at(1) != TK_LPAREN {
		return self.parse_fn(false, false)
	}

	if k == TK_UNDERSCORE and self.peek_at(1) == TK_COLON_EQ {
		sp := Span(self.file, self.cur_span().start, self.tok_span(self.pos + 1).end)
		self.error_fix(
			sp,
			"'_ := value' was removed; write 'void value' to run an expression and drop its result on purpose",
			"void",
		)
		return AST_NONE
	}

	if k == TK_IDENT and self.peek_word() == "let" {
		nk := self.peek_at(1)

		if (
			nk == TK_IDENT
			or nk == TK_UNDERSCORE
			or nk == TK_LBRACKET
			or nk == TK_LBRACE
		) {
			msg := "'let' was removed; bind with 'x := value' (or 'x Type := value'), destructure with '[a, b] := value', and use 'var x = value' for a mutable binding"

			if nk == TK_IDENT and self.peek_at(2) == TK_EQ {
				bname := self.tok_text(self.pos + 1)
				sp := Span(
					self.file,
					self.cur_span().start,
					self.tok_span(self.pos + 2).end,
				)
				self.error_fix(sp, msg, f"{bname} :=")
			} else {
				self.error(msg)
			}

			return AST_NONE
		}
	}

	if k == TK_IDENT and self.peek_word() == "pass" {
		nk := self.peek_at(1)

		if nk == TK_NEWLINE or nk == TK_RBRACE or nk == TK_EOF {
			self.error_fix(
				self.cur_span(),
				"'pass' is not a keyword; write 'void' for an empty block or match arm",
				"void",
			)
			return AST_NONE
		}
	}

	if k == TK_IDENT and self.peek_word() == "try" and self.peek_at(1) == TK_LBRACE {
		self.error_at(self.cur_span(), TRY_REMOVED)
		return AST_NONE
	}

	if k == TK_IDENT and self.peek_at(1) == TK_COMMA {
		self.error_at(
			self.cur_span(),
			"a statement cannot start with a comma-separated list of names: write one binding per line ('a := f()'), or destructure one value with '[a, b] := value'",
		)
		return AST_NONE
	}

	if k == TK_IDENT and self.peek_at(1) == TK_COLON {
		bname := self.peek_word()
		self.error_fix(
			self.tok_span(self.pos + 1),
			f"remove the ':' between '{bname}' and its type; write {bname} Type",
			"",
		)
		return AST_NONE
	}

	if k == TK_VAR {
		self.pos += 1

		if self.peek() == TK_LPAREN {
			// `var ( a = 1; b = 2 )` binding group
			self.pos += 1
			self.skip_newlines()

			var grp = List[UInt32]()

			while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
				if is_contextual_name(self.peek()) {
					gname := self.intern_advance()
					if self.peek() != TK_EQ { _gt := self.parse_type_atom() }

					_geq := self.expect(TK_EQ, "`=`")
					ginit := self.parse_expr(1)
					grp.append(
						self.ast.add_node(
							NK_VAR,
							gname,
							ginit,
							Span(
								self.file,
								start,
								self.cur_span().end,
							),
						)
					)
				} else {
					self.pos += 1
				}

				self.skip_newlines()
			}

			_rp := self.expect(TK_RPAREN, "`)`")
			ex := self.ast.extra.length().to_uint32() or 0
			for g in grp { _p := self.ast.push_extra(g) }
			return self.ast.add_node(
				NK_BLOCK,
				ex,
				grp.length().to_uint32() or 0,
				Span(self.file, start, self.cur_span().end),
			)
		}

		if self.peek() == TK_LBRACKET or self.peek() == TK_LBRACE {
			items := self.parse_destruct_pattern(self.peek())
			_eq := self.expect(TK_EQ, "`=`")
			init := self.parse_expr(1)
			return self.desugar_destruct_block(
				items,
				init,
				NK_VAR,
				Span(self.file, start, self.cur_span().end),
			)
		}

		if not is_contextual_name(self.peek()) {
			_nm := self.expect(TK_IDENT, "variable name")
			return AST_NONE
		}

		vname := self.peek_word()
		name_sp := self.cur_span()
		name_id := self.intern_advance()

		if self.peek() == TK_COLON {
			self.error_fix(
				self.cur_span(),
				f"remove the ':' between '{vname}' and its type; write {vname} Type",
				"",
			)
			return AST_NONE
		}

		var ty_node = AST_NONE

		// Optional explicit type `var x Int = 0`
		if self.peek() != TK_EQ {
			ty_node = self.parse_type_atom()
		}

		_eq := self.expect(TK_EQ, "`=`")
		init := self.parse_expr(1)

		if ty_node != AST_NONE {
			ex := self.ast.push_extra(1)
			_t := self.ast.push_extra(ty_node)
			_i := self.ast.push_extra(init)
			return self.ast.add_node(
				NK_TYPED_BIND,
				name_id,
				ex,
				Span(self.file, start, self.cur_span().end),
			)
		}

		var_node := self.ast.add_node(
			NK_VAR,
			name_id,
			init,
			Span(self.file, start, self.cur_span().end),
		)
		self.ast.name_spans[var_node] = name_sp
		return var_node
	}

	if k == TK_WHILE {
		self.pos += 1

		prev_nb := self.no_brace
		self.no_brace = true

		cond := self.parse_expr(1)
		self.no_brace = prev_nb

		if self.peek() == TK_COLON_EQ {
			self.error(WHILE_BINDING_MSG)
			return AST_NONE
		}

		body := self.parse_block()
		return self.ast.add_node(
			NK_WHILE,
			cond,
			body,
			Span(self.file, start, self.cur_span().end),
		)
	}

	if k == TK_FOR {
		self.pos += 1

		if self.peek() == TK_VAR {
			self.error(FOR_VAR_MSG)
			return AST_NONE
		}

		var name_id UInt32 = 0
		var for_items = List[DestructItem]()
		var pat_start = start
		var pat_end = start

		if (
			self.peek() == TK_LPAREN
			or self.peek() == TK_LBRACKET
			or self.peek() == TK_LBRACE
		) {
			pat_start = self.cur_span().start
			for_items = self.parse_destruct_pattern(self.peek())
			pat_end = if self.pos > 0 {
				self.tok_span(self.pos - 1).end
			} else {
				pat_start
			}
			name_id = self.ast.strings.intern(f"__ds_{self.ast.tags.length()}")
		} else if is_contextual_name(self.peek()) or self.peek() == TK_UNDERSCORE {
			name_id = self.intern_advance()

			if self.peek() == TK_COMMA {
				self.error(FOR_COMMA_MSG)
				return AST_NONE
			}
		}

		_in := self.expect(TK_IN, "`in`")
		prev_nb := self.no_brace
		self.no_brace = true

		iter := self.parse_expr(1)
		self.no_brace = prev_nb

		var body = self.parse_block()

		if (
			not for_items.is_empty()
			and body != AST_NONE
			and self.ast.tag(body) == NK_BLOCK
		) {
			sp := Span(self.file, start, self.cur_span().end)
			pat_span := Span(self.file, pat_start, pat_end)
			var combined = self.emit_destruct_stmts(
				name_id,
				for_items,
				NK_LET,
				pat_span,
				false,
			)
			bex := self.ast.lhs(body).to_int()
			bcnt := self.ast.rhs(body).to_int()
			for bi in 0..bcnt {
				combined.append(self.ast.extra[bex + bi])
			}

			new_ex := self.ast.extra.length().to_uint32() or 0
			for s in combined { _p := self.ast.push_extra(s) }
			body = self.ast.add_node(
				NK_BLOCK,
				new_ex,
				combined.length().to_uint32() or 0,
				sp,
			)
		}

		ex := self.ast.push_extra(iter)
		_b := self.ast.push_extra(body)
		return self.ast.add_node(
			NK_FOR,
			name_id,
			ex,
			Span(self.file, start, self.cur_span().end),
		)
	}

	// Immutable binding: `x := e` or typed `x Type := e`
	if (
		(k == TK_IDENT or k == TK_UNDERSCORE or k == TK_NULL)
		and self.peek_at(1) == TK_COLON_EQ
	) {
		name_id := self.intern_advance()
		head := Span(self.file, start, self.cur_span().end)
		head_end := self.tok_span(self.pos).end
		self.pos += 1

		init := self.parse_expr(1)
		let_node := self.ast.add_node(
			NK_LET,
			name_id,
			init,
			Span(self.file, start, self.cur_span().end),
		)
		self.ast.let_head_spans[let_node] = Span(self.file, head.start, head_end)
		return let_node
	}

	// Check typed binding `name Type := expr` via lookahead
	if (
		(k == TK_IDENT or k == TK_UNDERSCORE or k == TK_NULL)
		and self.looks_like_typed_bind()
	) {
		name_id := self.intern_advance()
		ty_node := self.parse_type_atom()

		if self.peek() == TK_EQ {
			self.error_fix(
				self.cur_span(),
				"an immutable binding uses ':=' after its type: write 'x Type := value'; '=' binds only after 'var'",
				":=",
			)
			return AST_NONE
		}

		_ce := self.expect(TK_COLON_EQ, "`:=`")
		init := self.parse_expr(1)
		ex := self.ast.push_extra(0)
		_t := self.ast.push_extra(ty_node)
		_i := self.ast.push_extra(init)
		return self.ast.add_node(
			NK_TYPED_BIND,
			name_id,
			ex,
			Span(self.file, start, self.cur_span().end),
		)
	}

	// Destructuring binding `(a, b) := expr` or `{a, b} := expr`
	if (k == TK_LPAREN or k == TK_LBRACE) and self.looks_like_destruct_bind() {
		close_tok := if k == TK_LPAREN { TK_RPAREN } else { TK_RBRACE }
		self.pos += 1
		self.skip_newlines()

		while self.peek() != close_tok and self.peek() != TK_EOF {
			before := self.pos

			if is_contextual_name(self.peek()) or self.peek() == TK_UNDERSCORE {
				self.pos += 1

				if self.peek() == TK_COLON {
					self.pos += 1
					if is_contextual_name(self.peek()) or self.peek() == TK_UNDERSCORE {
						self.pos += 1
					}
				}
			}

			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}

			if self.pos == before { self.pos += 1 }
		}

		_rc := self.expect(close_tok, if k == TK_LPAREN { "`)`" } else { "`}`" })
		_ce := self.expect(TK_COLON_EQ, "`:=`")
		init := self.parse_expr(1)
		return self.ast.add_node(
			NK_LET,
			0,
			init,
			Span(self.file, start, self.cur_span().end),
		)
	}

	// Expression or assignment (`target = rhs`, `target += rhs`, ...)
	start_tok := self.pos
	lhs := self.parse_expr(1)

	if is_assign_op(self.peek()) {
		op_tok := self.peek()
		op_span := self.cur_span()
		self.pos += 1

		rhs := self.parse_expr(1)
		var value = rhs
		target_tag := self.ast.tag(lhs)

		if (
			lhs != AST_NONE
			and target_tag != NK_IDENT
			and target_tag != NK_MEMBER
			and target_tag != NK_INDEX
		) {
			self.error_at(self.tok_span(start_tok), ASSIGN_TARGET_MSG)
			return AST_NONE
		}

		if op_tok != TK_EQ {
			ex := self.ast.push_extra(lhs)
			_r := self.ast.push_extra(rhs)
			value = self.ast.add_node(NK_BINARY, assign_binop(op_tok), ex, op_span)
		}

		if self.ast.tag(lhs) == NK_IDENT {
			return self.ast.add_node(
				NK_ASSIGN,
				self.ast.lhs(lhs),
				value,
				Span(self.file, start, self.cur_span().end),
			)
		}

		return self.ast.add_node(
			NK_ASSIGN_TARGET,
			lhs,
			value,
			Span(self.file, start, self.cur_span().end),
		)
	}

	// The operand of `void` is the statement after the marker and may be any
	// expression.
	voided := start_tok > 0 and self.tokens.kinds[start_tok - 1] == TK_VOID

	if (
		not self.value_ok
		and not voided
		and lhs != AST_NONE
		and not self.is_statement_expr(lhs)
		and not (self.bench_body and self.peek_non_nl() == TK_RBRACE)
	) {
		var msg = if self.peek() == TK_COMMA { COMMA_STATEMENT_MSG.clone() } else { STANDALONE_MSG.clone() }

		if self.ast.tag(lhs) == NK_IDENT {
			foreign := foreign_keyword_advice(self.tok_text(start_tok))
			if foreign != null { msg = foreign }
		}

		self.error_at(self.tok_span(start_tok), msg)
		return AST_NONE
	}

	return self.ast.add_node(
		NK_EXPR_STMT,
		lhs,
		0,
		Span(self.file, start, self.cur_span().end),
	)
}

// A call, a call followed by `?`, a match, or an `if` statement may stand alone.
fn Parser.is_statement_expr(expr UInt32) Bool {
	tag := self.ast.tag(expr)
	if tag == NK_TRY {
		return self.is_call_node(self.ast.lhs(expr))
	}

	return tag == NK_MATCH or tag == NK_IF or self.is_call_node(expr)
}

fn Parser.is_call_node(expr UInt32) Bool {
	tag := self.ast.tag(expr)
	return tag == NK_CALL or tag == NK_CALL_EXPR or tag == NK_VOID_STMT
}

fn Parser.looks_like_typed_bind() Bool {
	// `name <type> :=` (or `name <type> =`) on the same line, matching C's typed_binding_ahead.
	if self.pos + 1 >= self.tokens.length() { return false }

	second := self.tokens.kinds[self.pos + 1]
	spaced_paren := (
		second == TK_LPAREN
		and self.tokens.starts[self.pos + 1] != self.tokens.ends[self.pos]
	)
	if second != TK_IDENT and second != TK_FN and not spaced_paren {
		return false
	}

	var i = self.pos + 1
	var depth = 0

	while i < self.tokens.length() {
		tk := self.tokens.kinds[i]

		if tk == TK_LPAREN or tk == TK_LBRACKET or tk == TK_LBRACE {
			depth += 1
		} else if tk == TK_RPAREN or tk == TK_RBRACKET or tk == TK_RBRACE {
			if depth == 0 { return false }

			depth -= 1
		} else if tk == TK_COLON_EQ or tk == TK_EQ {
			return depth == 0
		} else if tk == TK_NEWLINE or tk == TK_EOF or tk == TK_COLON {
			if depth == 0 { return false }
		}

		i += 1
	}

	return false
}

fn Parser.looks_like_destruct_bind() Bool {
	close_tok := if self.peek() == TK_LPAREN { TK_RPAREN } else { TK_RBRACE }
	var i = self.pos + 1

	while i < self.tokens.length() {
		tk := self.tokens.kinds[i]
		if tk == close_tok {
			return (
				i + 1 < self.tokens.length()
				and self.tokens.kinds[i + 1] == TK_COLON_EQ
			)
		}
		if (
			not is_contextual_name(tk)
			and tk != TK_UNDERSCORE
			and tk != TK_COMMA
			and tk != TK_COLON
			and tk != TK_NEWLINE
		) {
			return false
		}

		i += 1
	}

	return false
}

fn Parser.looks_like_lambda_parens() Bool {
	var i = self.pos + 1
	var depth = 1

	while i < self.tokens.length() and depth > 0 {
		tk := self.tokens.kinds[i]

		if tk == TK_LPAREN {
			depth += 1
		} else if tk == TK_RPAREN {
			depth -= 1
		} else if tk == TK_EOF {
			return false
		}

		i += 1
	}

	return i < self.tokens.length() and self.tokens.kinds[i] == TK_ARROW
}

// ---- Expressions ----

// Equality and ordering share one level and do not chain, as in C.
COMPARE_PREC := 4

fn binop_prec(kind UInt8) Int {
	if kind == TK_PIPE { return 1 }
	if kind == TK_OR { return 2 }
	if kind == TK_AND { return 3 }
	if (
		kind == TK_EQ_EQ
		or kind == TK_BANG_EQ
		or kind == TK_LT
		or kind == TK_LT_EQ
		or kind == TK_GT
		or kind == TK_GT_EQ
	) { return COMPARE_PREC }
	if kind == TK_DOT_DOT { return 6 }
	if kind == TK_PLUS or kind == TK_MINUS { return 7 }
	if kind == TK_STAR or kind == TK_SLASH or kind == TK_PERCENT { return 8 }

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
	if kind == TK_PIPE { return BOP_PIPE }
	if kind == TK_DOT_DOT { return BOP_RANGE }

	return BOP_OR
}

fn var Parser.parse_expr(min_prec Int) UInt32 {
	var left UInt32 = AST_NONE

	if self.peek() == TK_NOT {
		span := self.cur_span()

		if min_prec > COMPARE_PREC {
			self.error_at(
				span,
				"not requires grouping at this operator position; wrap it in parentheses, e.g. a == (not b)",
			)
			return AST_NONE
		}

		self.pos += 1

		operand := self.parse_expr(COMPARE_PREC)
		left = self.ast.add_node(NK_UNARY, UOP_NOT, operand, span)
	} else {
		left = self.parse_unary()
	}

	var compared = false

	while true {
		// Allow continuation across newlines inside `(...)` or when the next line
		// starts with `|` or `.`; a line that starts with `and` or `or` begins a new
		// statement.
		saved := self.pos

		if self.peek() == TK_NEWLINE {
			nxt := self.peek_non_nl()
			if (self.paren_depth > 0 or nxt == TK_PIPE or nxt == TK_DOT) {
				self.skip_newlines()
			}
		}

		k := self.peek()

		if k == TK_DOT {
			left = self.parse_postfix(left)
			continue
		}

		if k == TK_AMP {
			first_idx := self.pos

			if (
				self.peek_at(1) == TK_AMP
				and self.tokens.starts[
					first_idx + 1
				] == self.tokens.ends[first_idx]
			) {
				self.error_word_op(
					first_idx,
					first_idx + 1,
					"'&&' is not an operator; write 'and' for logical and",
					"and",
				)
			} else {
				self.error(
					f"'&' is not an operator; write 'and' for logical and; {NO_BITWISE_HINT}"
				)
			}

			return left
		}

		prec := binop_prec(k)

		if prec < min_prec {
			self.pos = saved
			break
		}

		if self.is_increment(k, left) {
			o := if k == TK_PLUS { "+" } else { "-" }
			n := self.ast.strings.get(self.ast.lhs(left)).clone()
			self.error(f"Manuscript has no '{o}{o}' operator; write '{n} {o}= 1'")
			return left
		}

		if prec == COMPARE_PREC and compared {
			self.error(COMPARE_CHAIN_MSG)
			return left
		}

		op_idx := self.pos
		span := self.cur_span()
		self.pos += 1

		if k == TK_PIPE {
			if self.peek() == TK_PIPE {
				self.error_word_op(
					op_idx,
					self.pos,
					"'||' is not an operator; write 'or' for logical or, and '|' only to start a pipe step",
					"or",
				)
				return left
			}

			left = self.parse_pipe(left)
			continue
		}

		if self.paren_depth > 0 { self.skip_newlines() }

		right := self.parse_expr(prec + 1)
		ex := self.ast.push_extra(left)
		_r := self.ast.push_extra(right)
		left = self.ast.add_node(NK_BINARY, binop_code(k), ex, span)
		if prec == COMPARE_PREC { compared = true }

		if k == TK_DOT_DOT and self.peek() == TK_DOT_DOT {
			self.error(RANGE_CHAIN_MSG)
			return left
		}
	}

	return left
}

// `x++` and `x--` as a statement parse as two operators.
fn Parser.is_increment(k UInt8, left UInt32) Bool {
	if k != TK_PLUS and k != TK_MINUS { return false }
	return (
		self.ast.tag(left) == NK_IDENT
		and self.peek_at(1) == k
		and self.peek_at(2) == TK_NEWLINE
	)
}

// An argument with no label. A `name = value` label, a `var` marker and a `name -> ...`
// closure are the habits of other languages, so each gets its own message.
fn var Parser.parse_plain_argument() UInt32 {
	if is_contextual_name(self.peek()) and self.peek_at(1) == TK_EQ {
		self.error_at(
			self.tok_span(self.pos + 1),
			f"argument labels use a colon; write {self.peek_word()}: value",
		)
		return AST_NONE
	}

	if self.peek() == TK_VAR {
		sp := Span(self.file, self.cur_span().start, self.tok_span(self.pos + 1).start)
		self.error_fix(sp, VAR_ARGUMENT_MSG, "")
		return AST_NONE
	}

	value := self.parse_expr(1)

	if self.ast.tag(value) == NK_IDENT and self.peek() == TK_THIN_ARROW {
		n := self.ast.strings.get(self.ast.lhs(value)).clone()
		self.error(
			f"there is no '->' closure; write '{n} => {n} + 1', or 'fn({n} Int) Int => {n} + 1' with explicit types"
		)
	}

	return value
}

fn var Parser.parse_pipe(left UInt32) UInt32 {
	if self.peek() == TK_DOT {
		return self.parse_postfix(left)
	}

	if (
		self.peek() == TK_IDENT
		and self.peek_word() == "try"
		and self.peek_at(1) != TK_LPAREN
	) {
		self.error(TRY_REMOVED)
		return AST_NONE
	}

	step_start := self.cur_span().start
	var callee = AST_NONE

	if is_contextual_name(self.peek()) {
		name_id := self.intern_advance()
		callee = self.ast.add_node(
			NK_IDENT,
			name_id,
			0,
			Span(self.file, step_start, self.cur_span().end),
		)
	} else {
		self.error(pipe_step_error(self.peek(), self.peek_word()))
		return AST_NONE
	}

	while self.peek() == TK_DOT {
		self.pos += 1

		member_id := self.intern_advance()
		callee = self.ast.add_node(
			NK_MEMBER,
			callee,
			member_id,
			Span(self.file, step_start, self.cur_span().end),
		)
	}

	var args = [left]

	if self.peek() == TK_LPAREN {
		self.pos += 1
		self.paren_depth += 1

		prev_nb := self.no_brace
		self.no_brace = false
		self.skip_newlines()

		while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
			if is_contextual_name(self.peek()) and self.peek_at(1) == TK_COLON {
				lbl_start := self.cur_span().start
				lbl_id := self.intern_advance()
				self.pos += 1

				val_expr := self.parse_expr(1)
				args.append(
					self.ast.add_node(
						NK_NAMED_ARG,
						lbl_id,
						val_expr,
						Span(
							self.file,
							lbl_start,
							self.cur_span().end,
						),
					)
				)
			} else {
				args.append(self.parse_plain_argument())
			}

			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}
		}

		self.no_brace = prev_nb
		self.paren_depth -= 1

		_rp := self.expect(TK_RPAREN, "`)`")
	}

	ex := self.ast.push_extra(args.length().to_uint32() or 0)
	for arg in args {
		_a := self.ast.push_extra(arg)
	}

	span := Span(self.file, step_start, self.cur_span().end)
	var step = if self.ast.tag(callee) == NK_IDENT {
		self.ast.add_node(NK_CALL, self.ast.lhs(callee), ex, span)
	} else {
		self.ast.add_node(NK_CALL_EXPR, callee, ex, span)
	}

	if self.peek() == TK_QUESTION {
		q_span := self.cur_span()
		self.pos += 1
		step = self.ast.add_node(NK_TRY, step, 0, q_span)
	}

	return step
}

fn var Parser.parse_unary() UInt32 {
	k := self.peek()

	if k == TK_IDENT and self.peek_word() == "try" {
		nk := self.peek_at(1)

		if (
			nk == TK_IDENT
			or nk == TK_INT
			or nk == TK_FLOAT
			or nk == TK_STRING
			or nk == TK_FSTRING
			or nk == TK_RSTRING
			or nk == TK_MATCH
			or nk == TK_NEWLINE
		) {
			try_sp := self.cur_span()
			self.pos += 1

			op_start_idx := self.pos

			if nk != TK_NEWLINE and nk != TK_MATCH {
				op_node := self.parse_expr(1)
				op_tag := self.ast.tag(op_node)
				last_idx := self.pos - 1
				is_chain := (
					op_tag == NK_IDENT
					or op_tag == NK_MEMBER
					or op_tag == NK_CALL
					or op_tag == NK_CALL_EXPR
					or op_tag == NK_INDEX
					or op_tag == NK_TYPE_APPLY
				)

				if (
					not self.has_error()
					and is_chain
					and last_idx >= op_start_idx
					and self.tokens.starts[
						op_start_idx
					] < self.tokens.ends[last_idx]
				) {
					lo := self.tokens.starts[op_start_idx].to_int()
					hi := self.tokens.ends[last_idx].to_int()
					expr_txt := self.source.slice(lo, hi)
					full_sp := Span(self.file, try_sp.start, self.tokens.ends[last_idx])
					self.error_fix(full_sp, TRY_REMOVED, f"{expr_txt}?")
					return AST_NONE
				}
			}

			self.error_at(try_sp, TRY_REMOVED)
			return AST_NONE
		}
	}

	if k == TK_PLUS {
		span := self.cur_span()
		self.pos += 1

		operand := self.parse_unary()
		return self.ast.add_node(NK_UNARY, UOP_POS, operand, span)
	}

	if k == TK_MINUS and self.peek_at(1) == TK_INT and self.peek_at(2) != TK_DOT {
		span := self.cur_span()
		self.pos += 1

		raw := self.peek_word().replace("_", "")

		if raw == "9223372036854775808" {
			self.pos += 1

			val := -9223372036854775807 - 1
			idx := self.ast.add_int(val)
			return self.ast.add_node(NK_INT_LIT, idx, 0, span)
		}

		self.pos -= 1
	}

	if k == TK_NOT {
		self.error_at(
			self.cur_span(),
			"not requires grouping at this operator position; wrap it in parentheses, e.g. a == (not b)",
		)
		return AST_NONE
	}

	if k == TK_MINUS {
		span := self.cur_span()
		self.pos += 1

		operand := self.parse_unary()
		return self.ast.add_node(NK_UNARY, UOP_NEG, operand, span)
	}

	primary := self.parse_primary()
	return self.parse_postfix(primary)
}

fn var Parser.parse_postfix(base UInt32) UInt32 {
	var expr = base

	while true {
		k := self.peek()

		if k == TK_DOT {
			self.pos += 1

			span := self.cur_span()

			if not is_contextual_name(self.peek()) {
				_nm := self.expect(TK_IDENT, "member name")
				return AST_NONE
			}

			field_id := self.intern_advance()
			expr = self.ast.add_node(NK_MEMBER, expr, field_id, span)
			continue
		}

		if k == TK_QUESTION {
			span := self.cur_span()
			self.pos += 1
			expr = self.ast.add_node(NK_TRY, expr, 0, span)
			continue
		}

		if k == TK_LPAREN {
			expr = self.parse_call_postfix(expr)
			continue
		}

		if k == TK_LBRACKET {
			expr = self.parse_bracket_postfix(expr)
			continue
		}

		break
	}

	return expr
}

fn var Parser.parse_call_postfix(callee UInt32) UInt32 {
	start := self.ast.span(callee).start
	self.pos += 1  // `(`
	self.paren_depth += 1

	prev_nb := self.no_brace
	self.no_brace = false

	var args = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
		// Optional named argument label `label: expr`
		if is_contextual_name(self.peek()) and self.peek_at(1) == TK_COLON {
			lbl_start := self.cur_span().start
			lbl_id := self.intern_advance()
			self.pos += 1  // `:`

			val_expr := self.parse_expr(1)
			args.append(
				self.ast.add_node(
					NK_NAMED_ARG,
					lbl_id,
					val_expr,
					Span(self.file, lbl_start, self.cur_span().end),
				)
			)
		} else {
			args.append(self.parse_plain_argument())
		}

		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	self.no_brace = prev_nb
	self.paren_depth -= 1

	_rp := self.expect(TK_RPAREN, "`)`")
	ex := self.ast.push_extra(args.length().to_uint32() or 0)
	for arg in args {
		_a := self.ast.push_extra(arg)
	}

	span := Span(self.file, start, self.cur_span().end)

	// Preserve NK_CALL for simple identifier callees (used by compiler/hir Stage 1a).
	if self.ast.tag(callee) == NK_IDENT {
		return self.ast.add_node(NK_CALL, self.ast.lhs(callee), ex, span)
	}

	return self.ast.add_node(NK_CALL_EXPR, callee, ex, span)
}

fn var Parser.parse_bracket_postfix(target UInt32) UInt32 {
	start := self.ast.span(target).start

	// Disambiguate generic type args `List[Int](...)` / `Map[String, Int]()` vs index
	// `xs[i]`
	if self.looks_like_type_args(self.ast.tag(target) == NK_MEMBER) {
		self.pos += 1

		var targs = List[UInt32]()
		self.skip_newlines()

		while self.peek() != TK_RBRACKET and self.peek() != TK_EOF {
			targs.append(self.parse_type_atom())
			self.skip_newlines()

			if self.peek() == TK_COMMA {
				self.pos += 1
				self.skip_newlines()
			} else {
				break
			}
		}

		_rb := self.expect(TK_RBRACKET, "`]`")
		ex := self.ast.push_extra(targs.length().to_uint32() or 0)
		for ta in targs {
			_t := self.ast.push_extra(ta)
		}
		return self.ast.add_node(
			NK_TYPE_APPLY,
			target,
			ex,
			Span(self.file, start, self.cur_span().end),
		)
	}

	self.pos += 1  // `[`
	self.skip_newlines()

	idx := self.parse_expr(1)
	self.skip_newlines()

	if self.peek() == TK_COLON {
		self.error(SLICE_MSG)
		return target
	}

	_rb := self.expect(TK_RBRACKET, "`]`")
	return self.ast.add_node(
		NK_INDEX,
		target,
		idx,
		Span(self.file, start, self.cur_span().end),
	)
}

fn Parser.looks_like_type_args(after_member Bool) Bool {
	// Heuristic matching Manuscript's grammar: `[` followed by `&` or `fn(` or
	// Uppercase, and closing `]` followed by `(` or `.` or `[`.
	var i = self.pos + 1
	var depth = 1
	var has_comma = false

	while i < self.tokens.length() and depth > 0 {
		tk := self.tokens.kinds[i]

		if tk == TK_LBRACKET {
			depth += 1
		} else if tk == TK_RBRACKET {
			depth -= 1
		} else if tk == TK_COMMA and depth == 1 {
			has_comma = true
		} else if tk == TK_EOF {
			return false
		}

		i += 1
	}

	if i >= self.tokens.length() { return false }

	first := self.peek_at(1)

	if first == TK_IDENT {
		second := self.peek_at(2)
		if (
			second != TK_RBRACKET
			and second != TK_COMMA
			and second != TK_LBRACKET
			and second != TK_QUESTION
			and second != TK_BANG
			and second != TK_DOT
		) { return false }
	}

	// `recv.method[T]` ends a value, so a member target also ends type arguments at a
	// line, argument or block end. A single bare name `[K]` without `(` or `.` is left
	// as `NK_INDEX` so HIR can disambiguate `recv.method[T]` vs `recv.field[CONST]`.
	after := self.tokens.kinds[i]
	ends_value := (
		after == TK_NEWLINE
		or after == TK_EOF
		or after == TK_RPAREN
		or after == TK_COMMA
		or after == TK_RBRACE
	)
	if (
		not has_comma
		and after != TK_LPAREN
		and after != TK_DOT
		and (
			not (after_member and ends_value)
			or (i == self.pos + 3 and first == TK_IDENT)
		)
	) { return false }
	if first == TK_AMP or first == TK_FN { return true }

	if first == TK_IDENT {
		w := self.tok_text(self.pos + 1)

		if not w.is_empty() {
			c := w.view_bytes().get(0)
			return c >= 65 and c <= 90
		}
	}

	return false
}

fn var Parser.parse_primary() UInt32 {
	k := self.peek()
	span := self.cur_span()

	if k == TK_INT {
		idx := self.advance()
		raw := self.tok_text(idx).replace("_", "")
		val := parse_int_literal(raw)
		int_id := self.ast.add_int(val)
		return self.ast.add_node(NK_INT_LIT, int_id, 0, span)
	}

	if k == TK_FLOAT {
		sid := self.intern_advance()
		return self.ast.add_node(NK_FLOAT_LIT, sid, 0, span)
	}

	if k == TK_TRUE or k == TK_FALSE {
		self.pos += 1

		flag UInt32 := if k == TK_TRUE { 1 } else { 0 }
		return self.ast.add_node(NK_BOOL_LIT, flag, 0, span)
	}

	if k == TK_NULL {
		self.pos += 1
		return self.ast.add_node(NK_NULL_LIT, 0, 0, span)
	}

	if k == TK_VOID {
		self.pos += 1
		return self.ast.add_node(NK_VOID_LIT, 0, 0, span)
	}

	if k == TK_STRING or k == TK_RSTRING {
		idx := self.advance()
		raw := self.tok_text(idx)
		is_raw := k == TK_RSTRING
		inner := if is_raw {
			if (
				raw.length() >= 7
				and raw.starts_with("r\"\"\"")
				and raw.ends_with("\"\"\"")
			) {
				dedent_multiline(raw.slice(4, raw.length() - 3))
			} else if (
				raw.length() >= 3
				and raw.starts_with("r\"")
				and raw.ends_with("\"")
			) {
				raw.slice(2, raw.length() - 1)
			} else {
				raw
			}
		} else {
			if (
				raw.length() >= 6
				and raw.starts_with("\"\"\"")
				and raw.ends_with("\"\"\"")
			) {
				dedent_multiline(raw.slice(3, raw.length() - 3))
			} else if raw.length() >= 2 {
				raw.slice(1, raw.length() - 1)
			} else {
				raw
			}
		}
		str_id := self.ast.strings.intern(inner)
		return self.ast.add_node(NK_STR_LIT, str_id, if is_raw { 1 } else { 0 }, span)
	}

	if k == TK_FSTRING {
		sid := self.intern_advance()
		return self.ast.add_node(NK_FSTR_LIT, sid, 0, span)
	}

	if k == TK_IF {
		return self.parse_if(self.pos != self.stmt_pos or self.value_ok)
	}
	if k == TK_MATCH {
		return self.parse_match()
	}
	if k == TK_FN {
		return self.parse_fn_lambda()
	}
	if k == TK_LBRACKET {
		return self.parse_list_lit()
	}
	if k == TK_LBRACE and not self.no_brace {
		return self.parse_map_lit()
	}

	if k == TK_LPAREN {
		if self.looks_like_lambda_parens() {
			return self.parse_short_lambda()
		}

		lp_sp := self.cur_span()
		self.pos += 1
		self.paren_depth += 1
		self.skip_newlines()

		if self.peek() == TK_RPAREN {
			self.pos += 1
			self.paren_depth -= 1
			self.error_at(
				lp_sp,
				"'()' is not a value; the Void value is written 'void'",
			)
			return AST_NONE
		}

		inner := self.parse_expr(1)
		self.skip_newlines()
		self.paren_depth -= 1

		if self.ast.tag(inner) == NK_IDENT and is_contextual_name(self.peek()) {
			self.error(CLOSURE_TYPED_MSG)
			return inner
		}

		if self.peek() == TK_COMMA {
			self.error(TUPLE_MSG)
			return inner
		}

		_rp := self.expect(TK_RPAREN, "`)`")
		return inner
	}

	// Single-parameter shorthand lambda `x => expr`
	if (k == TK_IDENT or k == TK_UNDERSCORE) and self.peek_at(1) == TK_ARROW {
		pstart := self.cur_span().start
		pname := self.intern_advance()
		self.pos += 1  // `=>`
		if self.peek() == TK_RETURN { self.pos += 1 }
		if (
			self.peek() == TK_VOID
			and self.peek_at(1) != TK_RPAREN
			and self.peek_at(1) != TK_COMMA
			and self.peek_at(1) != TK_RBRACE
			and self.peek_at(1) != TK_NEWLINE
			and self.peek_at(1) != TK_EOF
		) {
			self.pos += 1
		}

		var body = if self.peek() == TK_LBRACE {
			self.parse_block()
		} else {
			self.parse_expr(1)
		}
		body = self.finish_lambda_body(body, span.start)

		ex := self.ast.push_extra(1)
		_p := self.ast.push_extra(pname)
		_ht := self.ast.push_extra(0)
		_pf := self.ast.push_extra(0)
		_ps := self.ast.push_extra(pstart)
		return self.ast.add_node(
			NK_LAMBDA,
			ex,
			body,
			Span(self.file, span.start, self.cur_span().end),
		)
	}

	if (
		k == TK_IDENT
		or k == TK_SELF
		or k == TK_UNDERSCORE
		or k == TK_FIXTURE
		or k == TK_TEST
	) {
		name_id := self.intern_advance()
		return self.ast.add_node(NK_IDENT, name_id, 0, span)
	}

	found_str := describe_token(self.peek(), self.peek_word())
	before := if self.pos > 0 { self.tokens.kinds[self.pos - 1] } else { TK_EOF }
	self.error(
		f"expected an expression, found {found_str}; {expression_hint(self.peek(), before, self.peek_word())}"
	)
	self.pos += 1
	return AST_NONE
}

fn parse_int_literal(raw String) Int {
	if raw.starts_with("0x") or raw.starts_with("0X") {
		return parse_radix(raw.slice(2, raw.length()), 16)
	}
	if raw.starts_with("0b") or raw.starts_with("0B") {
		return parse_radix(raw.slice(2, raw.length()), 2)
	}
	if raw.starts_with("0o") or raw.starts_with("0O") {
		return parse_radix(raw.slice(2, raw.length()), 8)
	}

	parsed := raw.parse_int()
	if parsed != null { return parsed }

	// Values in (INT64_MAX .. UINT64_MAX]: split last digit to avoid signed overflow.
	if raw.length() > 1 {
		prefix := raw.slice(0, raw.length() - 1).parse_int()
		last := raw.slice(raw.length() - 1, raw.length()).parse_int()

		if prefix != null and last != null {
			if prefix >= 1844674407370955160 {
				return (prefix - 1844674407370955161) * 10 + (last - 6)
			}

			base := -9223372036854775807 - 1
			half := prefix - 922337203685477580
			return base + half * 10 + (last - 8)
		}
	}

	return 0
}

fn parse_radix(digits String, base Int) Int {
	bytes := digits.view_bytes()
	limb := 4294967296
	half := 2147483648
	var hi = 0
	var lo = 0

	for i in 0..bytes.length() {
		c := bytes.get(i)
		d := if c >= 48 and c <= 57 {
			(c - 48).to_int()
		} else if c >= 65 and c <= 70 {
			(c - 55).to_int()
		} else if c >= 97 and c <= 102 {
			(c - 87).to_int()
		} else {
			0
		}
		lo_next := lo * base + d
		carry := lo_next / limb
		lo = lo_next % limb
		hi = hi * base + carry
		if hi >= limb { return 0 }
	}

	if hi < half { return hi * limb + lo }

	return (-9223372036854775807 - 1) + (hi - half) * limb + lo
}

fn var Parser.parse_short_lambda() UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `(`

	var params = List[UInt32]()
	var pvars = List[UInt32]()
	var pstarts = List[UInt32]()
	var destruct_prelude = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
		var is_var UInt32 = 0

		while self.peek() == TK_VAR or is_mode_word(self.peek_word()) {
			if self.peek() == TK_VAR { is_var += 1 }
			if self.peek_word() == "move" { is_var += 2 }
			if self.peek_word() == "hold" { is_var += 4 }
			self.pos += 1
		}

		if self.peek() == TK_LBRACKET or self.peek() == TK_LBRACE {
			open_k := self.peek()
			pstart := self.cur_span().start
			items := self.parse_destruct_pattern(open_k)
			tmp_id := self.ast.strings.intern(f"__lp_{self.ast.tags.length()}")
			params.append(tmp_id)
			pvars.append(is_var)
			pstarts.append(pstart)
			destruct_prelude.extend(
				self.emit_destruct_stmts(
					tmp_id,
					items,
					NK_LET,
					Span(self.file, pstart, self.cur_span().end),
				)
			)
		} else if is_contextual_name(self.peek()) or self.peek() == TK_UNDERSCORE {
			pstarts.append(self.cur_span().start)
			params.append(self.intern_advance())
			pvars.append(is_var)

			if is_contextual_name(self.peek()) {
				self.error(CLOSURE_TYPED_MSG)
				return AST_NONE
			}
		}

		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	_rp := self.expect(TK_RPAREN, "`)`")
	_ar := self.expect(TK_ARROW, "`=>`")
	if self.peek() == TK_RETURN { self.pos += 1 }
	if (
		self.peek() == TK_VOID
		and self.peek_at(1) != TK_RPAREN
		and self.peek_at(1) != TK_COMMA
		and self.peek_at(1) != TK_RBRACE
		and self.peek_at(1) != TK_NEWLINE
		and self.peek_at(1) != TK_EOF
	) {
		self.pos += 1
	}

	var body = if self.peek() == TK_LBRACE {
		self.parse_block()
	} else {
		self.parse_expr(1)
	}
	body = self.finish_lambda_body(body, start)

	if not destruct_prelude.is_empty() {
		bsp := self.ast.span(body).clone()
		var stmts = destruct_prelude.clone()

		if self.ast.tag(body) == NK_BLOCK {
			bex := self.ast.lhs(body).to_int()
			bcnt := self.ast.rhs(body).to_int()
			for k in 0..bcnt {
				stmts.append(self.ast.extra[bex + k])
			}
		} else {
			stmts.append(self.ast.add_node(NK_RETURN, body, 0, bsp.clone()))
		}

		nbex := self.ast.extra.length().to_uint32() or 0
		for st in stmts {
			_p := self.ast.push_extra(st)
		}
		body = self.ast.add_node(NK_BLOCK, nbex, stmts.length().to_uint32() or 0, bsp)
	}

	ex := self.ast.push_extra(params.length().to_uint32() or 0)
	for p in params {
		_pp := self.ast.push_extra(p)
	}

	_ht := self.ast.push_extra(0)
	for flag in pvars {
		_pf := self.ast.push_extra(flag)
	}
	for ps in pstarts {
		_pp := self.ast.push_extra(ps)
	}
	return self.ast.add_node(
		NK_LAMBDA,
		ex,
		body,
		Span(self.file, start, self.cur_span().end),
	)
}

fn var Parser.finish_lambda_body(body, start UInt32) UInt32 {
	op := self.peek()
	if (
		op != TK_EQ
		and op != TK_COLON_EQ
		and op != TK_PLUS_EQ
		and op != TK_MINUS_EQ
		and op != TK_STAR_EQ
		and op != TK_SLASH_EQ
	) {
		return body
	}

	self.pos += 1

	rhs := self.parse_expr(1)
	sp := Span(self.file, start, self.cur_span().end)
	if op == TK_COLON_EQ and self.ast.tag(body) == NK_IDENT {
		return self.ast.add_node(NK_LET, self.ast.lhs(body), rhs, sp)
	}

	var val = rhs

	if op != TK_EQ and op != TK_COLON_EQ {
		bop := if op == TK_PLUS_EQ {
			BOP_ADD
		} else if op == TK_MINUS_EQ {
			BOP_SUB
		} else if op == TK_STAR_EQ {
			BOP_MUL
		} else {
			BOP_DIV
		}
		bex := self.ast.push_extra(body)
		_br := self.ast.push_extra(rhs)
		val = self.ast.add_node(NK_BINARY, bop, bex, sp.clone())
	}

	if self.ast.tag(body) == NK_IDENT {
		return self.ast.add_node(NK_ASSIGN, self.ast.lhs(body), val, sp)
	}

	return self.ast.add_node(NK_ASSIGN_TARGET, body, val, sp)
}

// True when the comma-separated bare names at the cursor end in a typed name,
// as in `fn(row, col Int)`: the whole run is one parameter group.
fn var Parser.bare_names_start_group() Bool {
	var at = 0
	while (
		(
			is_contextual_name(self.peek_at(at))
			or self.peek_at(at) == TK_UNDERSCORE
		)
		and self.peek_at(at + 1) == TK_COMMA
	) {
		at += 2
	}

	nxt := self.peek_at(at + 1)
	return (
		is_contextual_name(self.peek_at(at))
		and nxt != TK_COMMA
		and nxt != TK_RPAREN
	)
}

// `fn(x) => ...` and `fn(x) { ... }` name no types, so they are written without `fn`.
fn var Parser.untyped_closure_error(param_count Int) Bool {
	if self.peek() == TK_ARROW {
		self.error(CLOSURE_FN_ARROW_MSG)
		return true
	}

	if param_count == 0 { return false }

	one_line := self.peek() == TK_COLON and self.peek_at(1) != TK_NEWLINE
	self.error(if one_line { CLOSURE_ONE_LINE_MSG } else { CLOSURE_FN_BLOCK_MSG })
	return true
}

fn var Parser.parse_fn_lambda() UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `fn`

	if self.peek() != TK_LPAREN {
		// Bare `fn { ... }`, `fn x { ... }`, `fn x => ...` (C's LAMBDA_FN_BARE).
		while (
			self.peek() == TK_IDENT
			or (self.peek() == TK_VAR and self.peek_at(1) == TK_IDENT)
		) {
			if self.peek() == TK_VAR { self.pos += 1 }
			self.pos += 1

			if self.peek() == TK_COMMA {
				self.pos += 1
			} else {
				break
			}
		}

		if self.peek() == TK_ARROW {
			self.error(CLOSURE_FN_ARROW_MSG)
		} else {
			one_line := self.peek() == TK_COLON and self.peek_at(1) != TK_NEWLINE
			self.error(
				if one_line { CLOSURE_ONE_LINE_MSG } else { CLOSURE_FN_BLOCK_MSG }
			)
		}

		return AST_NONE
	}

	_lp := self.expect(TK_LPAREN, "`(`")
	var pnames = List[UInt32]()
	var ptypes = List[UInt32]()
	var ptn = List[UInt32]()
	var pv = List[UInt32]()
	var pd = List[UInt32]()
	var pm = List[UInt32]()
	var ps = List[UInt32]()
	var pstarts = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
		bare_start := self.cur_span().start

		if (
			(
				is_contextual_name(self.peek())
				or self.peek() == TK_UNDERSCORE
			)
			and (
				self.peek_at(1) == TK_COMMA
				or self.peek_at(1) == TK_RPAREN
			)
			and not self.bare_names_start_group()
		) {
			pnames.append(self.intern_advance())
			ptn.append(AST_NONE)
			pv.append(0)
			pd.append(AST_NONE)
			pm.append(0)
		} else {
			self.parse_param_group(pnames, ptypes, ptn, pv, pd, pm, ps)
		}

		for _n in pstarts.length()..pnames.length() {
			pstarts.append(bare_start)
		}
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	_rp := self.expect(TK_RPAREN, "`)`")
	var ret_node = AST_NONE
	if self.peek() != TK_LBRACE and self.peek() != TK_ARROW {
		ret_node = self.parse_type_atom()
	}
	if (
		ret_node == AST_NONE
		and ptypes.is_empty()
		and self.untyped_closure_error(pnames.length())
	) {
		return AST_NONE
	}

	var body = AST_NONE

	if self.peek() == TK_ARROW {
		self.pos += 1

		if self.peek() == TK_RETURN {
			ret_span := self.cur_span()
			self.pos += 1

			nxt := self.peek()

			if (
				nxt == TK_NEWLINE
				or nxt == TK_EOF
				or nxt == TK_RBRACE
				or nxt == TK_RPAREN
				or nxt == TK_COMMA
				or nxt == TK_RBRACKET
			) {
				rnode := self.ast.add_node(NK_RETURN, AST_NONE, 0, ret_span.clone())
				ex := self.ast.push_extra(rnode)
				body = self.ast.add_node(NK_BLOCK, ex, 1, ret_span)
			} else {
				body = self.parse_expr(1)
			}
		} else {
			if (
				self.peek() == TK_VOID
				and self.peek_at(1) != TK_RPAREN
				and self.peek_at(1) != TK_COMMA
				and self.peek_at(1) != TK_RBRACE
				and self.peek_at(1) != TK_NEWLINE
				and self.peek_at(1) != TK_EOF
			) {
				self.pos += 1
			}
			body = self.parse_expr(1)
		}
	} else {
		body = self.parse_block()
	}

	ex := self.ast.push_extra(pnames.length().to_uint32() or 0)
	for p in pnames {
		_pp := self.ast.push_extra(p)
	}

	_ht := self.ast.push_extra(1)
	for tn in ptn {
		_pt := self.ast.push_extra(tn)
	}

	_rn := self.ast.push_extra(ret_node)

	for k in 0..pv.length() {
		mode := if k < pm.length() { pm[k] } else { 0 }
		_pf := self.ast.push_extra(pv[k] + mode * 2)
	}

	for at in pstarts {
		_pp := self.ast.push_extra(at)
	}

	// The defaults, one per parameter (AST_NONE where none is written), when every
	// parameter has an entry.
	if pd.length() == pnames.length() {
		for d in pd {
			_pd := self.ast.push_extra(d)
		}
	}
	return self.ast.add_node(
		NK_LAMBDA,
		ex,
		body,
		Span(self.file, start, self.cur_span().end),
	)
}

fn var Parser.parse_list_lit() UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `[`

	prev_nb := self.no_brace
	self.no_brace = false
	self.paren_depth += 1

	var elems = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RBRACKET and self.peek() != TK_EOF {
		elems.append(self.parse_expr(1))
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	self.paren_depth -= 1

	_rb := self.expect(TK_RBRACKET, "`]`")
	self.no_brace = prev_nb

	ex := self.ast.extra.length().to_uint32() or 0
	for e in elems {
		_p := self.ast.push_extra(e)
	}
	return self.ast.add_node(
		NK_LIST_LIT,
		ex,
		elems.length().to_uint32() or 0,
		Span(self.file, start, self.cur_span().end),
	)
}

fn var Parser.parse_map_lit() UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `{`
	self.paren_depth += 1

	var pairs = List[UInt32]()
	self.skip_newlines()

	while self.peek() != TK_RBRACE and self.peek() != TK_EOF {
		key := self.parse_expr(1)
		_c := self.expect(TK_COLON, "`:`")
		val := self.parse_expr(1)
		pairs.append(key)
		pairs.append(val)
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		} else {
			break
		}
	}

	self.paren_depth -= 1

	_rb := self.expect(TK_RBRACE, "`}`")
	ex := self.ast.extra.length().to_uint32() or 0
	for p in pairs {
		_pp := self.ast.push_extra(p)
	}
	return self.ast.add_node(
		NK_MAP_LIT,
		ex,
		(pairs.length() / 2).to_uint32() or 0,
		Span(self.file, start, self.cur_span().end),
	)
}

fn var Parser.parse_match() UInt32 {
	match_span := self.cur_span()
	start := match_span.start
	self.pos += 1  // `match`

	prev_nb := self.no_brace
	self.no_brace = true

	scrut := self.parse_expr(1)
	self.no_brace = prev_nb

	_lb := self.expect(TK_LBRACE, "`{`")
	var arms = List[UInt32]()
	diag_count := self.ast.diags.length()
	self.skip_newlines()

	var failed = false

	while self.peek() != TK_RBRACE and self.peek() != TK_EOF {
		before := self.pos
		self.tainted = false

		if (
			self.peek() == TK_IDENT
			and self.peek_word() == "case"
			and self.peek_at(1) != TK_ARROW
			and self.peek_at(1) != TK_LPAREN
		) {
			case_sp := self.cur_span()
			next_start := if self.pos + 1 < self.tokens.length() {
				self.tokens.starts[self.pos + 1]
			} else {
				case_sp.end
			}
			self.error_fix(
				Span(self.file, case_sp.start, next_start),
				"match arms use bare variant names, e.g. Paid(receipt) => value or Missing => value; remove the legacy 'case' prefix",
				"",
			)
			self.pos += 1
		}

		pat := self.parse_pattern()

		// Optional guard `if cond`
		if self.peek() == TK_IF {
			self.error(MATCH_GUARD_MSG)
		}

		_ar := self.expect(TK_ARROW, "`=>`")
		ak := self.peek()
		outer_value := self.value_ok
		self.value_ok = true

		body := if ak == TK_LBRACE {
			self.parse_block_in(true)
		} else {
			self.parse_stmt()
		}
		self.value_ok = outer_value

		if ak == TK_LBRACE and body != AST_NONE and self.ast.tag(body) == NK_BLOCK {
			ex_start := self.ast.lhs(body).to_int()
			stmt_count := self.ast.rhs(body).to_int()
			var si = 0

			while si + 1 < stmt_count {
				stmt_id := self.ast.extra[ex_start + si]

				if self.ast.tag(stmt_id) == NK_EXPR_STMT {
					inner := self.ast.lhs(stmt_id)

					if not self.is_statement_expr(inner) {
						st_sp := self.ast.spans[stmt_id.to_int()]
						self.error_point(
							Span(
								self.file,
								st_sp.start,
								st_sp.start,
							),
							"an arm value must be its final expression",
						)
						break
					}
				}

				si += 1
			}
		}

		arms.append(pat)
		arms.append(body)
		if self.panicking and self.peek() != TK_EOF {
			self.recover_statement(before)
		}
		self.skip_newlines()

		if self.peek() == TK_COMMA {
			self.pos += 1
			self.skip_newlines()
		}

		if self.pos == before { self.pos += 1 }
	}

	self.tainted = failed or self.tainted

	_rb := self.expect(TK_RBRACE, "`}`")

	if (
		arms.is_empty()
		and not self.has_error()
		and self.ast.diags.length() == diag_count
	) {
		self.error_at(
			match_span,
			"match requires at least one arm; add a case pattern or '_' arm under the header",
		)
		return AST_NONE
	}

	ex := self.ast.push_extra((arms.length() / 2).to_uint32() or 0)
	for a in arms {
		_p := self.ast.push_extra(a)
	}
	return self.ast.add_node(
		NK_MATCH,
		scrut,
		ex,
		Span(self.file, start, self.cur_span().end),
	)
}

fn var Parser.parse_pattern() UInt32 {
	pat := self.parse_single_pattern()
	if self.peek() == TK_PIPE {
		self.error(PATTERN_PIPE_MSG)
	}
	return pat
}

fn var Parser.parse_single_pattern() UInt32 {
	span := self.cur_span()
	k := self.peek()

	if k == TK_UNDERSCORE {
		self.pos += 1
		return self.ast.add_node(NK_IDENT, 0, 0, span)
	}

	if k == TK_MINUS {
		self.pos += 1

		inner := self.parse_single_pattern()
		return self.ast.add_node(NK_UNARY, UOP_NEG, inner, span)
	}

	if k == TK_INT {
		txt := self.tok_text(self.pos).replace("_", "")
		self.pos += 1

		val := parse_int_literal(txt)
		idx := self.ast.add_int(val)
		return self.ast.add_node(NK_INT_LIT, idx, 0, span)
	}

	if k == TK_TRUE or k == TK_FALSE {
		self.pos += 1
		return self.ast.add_node(NK_BOOL_LIT, if k == TK_TRUE { 1 } else { 0 }, 0, span)
	}

	if k == TK_NULL {
		self.pos += 1
		return self.ast.add_node(NK_NULL_LIT, 0, 0, span)
	}

	if k == TK_FLOAT or k == TK_STRING {
		sid := self.intern_string_advance()
		return self.ast.add_node(NK_STR_LIT, sid, 0, span)
	}

	if is_contextual_name(k) {
		first_id := self.intern_advance()
		var node = self.ast.add_node(NK_IDENT, first_id, 0, span.clone())

		// `Choice[String].Found(v)` names the instance a case belongs to.
		if self.peek() == TK_LBRACKET and self.looks_like_type_args(false) {
			node = self.parse_bracket_postfix(node)
		}

		while self.peek() == TK_DOT {
			self.pos += 1

			if is_contextual_name(self.peek()) {
				mem_id := self.intern_advance()
				node = self.ast.add_node(NK_MEMBER, node, mem_id, span.clone())
			}
		}

		if self.peek() == TK_LPAREN {
			self.pos += 1
			self.skip_newlines()

			var sub_pats = List[UInt32]()

			while self.peek() != TK_RPAREN and self.peek() != TK_EOF {
				if is_contextual_name(self.peek()) and self.peek_at(1) == TK_COLON {
					self.pos += 2
				}

				if not is_contextual_name(self.peek()) and self.peek() != TK_UNDERSCORE {
					_bad := self.expect_name()
					break
				}

				sub_pats.append(self.parse_pattern())
				self.skip_newlines()

				if self.peek() == TK_COMMA {
					self.pos += 1
					self.skip_newlines()
				} else {
					break
				}
			}

			_rp := self.expect(TK_RPAREN, "`)`")
			ex := self.ast.push_extra(sub_pats.length().to_uint32() or 0)
			for sp in sub_pats {
				_p := self.ast.push_extra(sp)
			}
			return self.ast.add_node(NK_CALL_EXPR, node, ex, span)
		}

		return node
	}

	self.error("expected pattern")
	self.pos += 1
	return AST_NONE
}

fn var Parser.parse_if(value Bool) UInt32 {
	start := self.cur_span().start
	self.pos += 1  // `if`

	if (
		self.peek() == TK_IDENT
		and self.peek_word() == "let"
		and self.starts_binding_target(self.peek_at(1))
	) {
		self.error(IF_LET_MSG)
		return AST_NONE
	}

	prev_nb := self.no_brace
	self.no_brace = true

	var cond = AST_NONE

	if self.peek() == TK_VAR {
		// `if var x = expr { ... }`
		bstart := self.cur_span().start
		self.pos += 1

		name_sp := self.cur_span()
		name_id := if is_contextual_name(self.peek()) { self.intern_advance() } else { 0 }
		_eq := self.expect(TK_EQ, "`=`")
		val := self.parse_expr(1)
		cond = self.ast.add_node(
			NK_VAR,
			name_id,
			val,
			Span(self.file, bstart, self.cur_span().end),
		)
		self.ast.name_spans[cond] = name_sp
	} else if (
		(self.peek() == TK_IDENT or self.peek() == TK_UNDERSCORE)
		and self.peek_at(1) == TK_COLON_EQ
	) {
		// `if x := expr { ... }`
		bstart := self.cur_span().start
		name_id := self.intern_advance()
		self.pos += 1  // `:=`

		val := self.parse_expr(1)
		cond = self.ast.add_node(
			NK_LET,
			name_id,
			val,
			Span(self.file, bstart, self.cur_span().end),
		)
	} else {
		cond = self.parse_expr(1)
	}

	self.no_brace = prev_nb

	then_node := self.parse_block_in(value)
	var else_node = AST_NONE

	if self.peek() == TK_ELSE {
		self.pos += 1

		if self.peek() == TK_IF {
			else_node = self.parse_if(value)
		} else {
			else_node = self.parse_block_in(value)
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

fn Parser.looks_like_const_decl() Bool {
	if self.peek() != TK_IDENT { return false }

	nk := self.peek_at(1)
	if nk == TK_COLON_EQ or nk == TK_COLON { return true }

	return self.looks_like_typed_bind()
}

fn var Parser.report_bad_top_level() Void {
	k := self.peek()
	word := self.peek_word()

	if k == TK_IDENT and word == "impl" {
		self.error(IMPL_REMOVED)
		return
	}

	if k == TK_VAR and self.peek_at(1) == TK_FN {
		sp := Span(self.file, self.cur_span().start, self.tok_span(self.pos + 1).end)
		self.error_fix(
			sp,
			"a method that changes its receiver is written fn var Type.name(), with var after fn",
			"fn var",
		)
		return
	}

	advice := foreign_decl_advice(k, word)

	if advice != null {
		rep := advice.replacement
		if (rep == null and (word == "const" or word == "val" or word == "final")) {
			if self.try_report_constant_fix(
				advice.message
			) { return }
		}

		if rep != null {
			self.error_fix(self.cur_span(), advice.message, rep)
		} else {
			self.error(advice.message)
		}

		return
	}

	if k == TK_EXPORT {
		self.error_fix(
			self.cur_span(),
			"'export' appears twice; write it once before the declaration",
			"",
		)
		return
	}

	if k == TK_IDENT and word == "opaque" {
		if self.peek_at(1) == TK_EXPORT {
			kw := if self.peek_at(
				2
			) == TK_ENUM { "enum" } else { "type" }
			self.error(
				f"misplaced 'opaque'; write 'export opaque {kw} Name \{ ... \}', with export first"
			)
		} else {
			self.error(
				"misplaced 'opaque'; 'opaque' applies only to a type or enum; write 'opaque type Name { ... }' or 'opaque enum Name { ... }', optionally after 'export'"
			)
		}

		return
	}

	found := describe_token(k, word)
	self.error(
		f"expected a module declaration or import, found {found}; top level holds only import, constants (NAME := value), fn, type, enum, interface, and test (optionally prefixed by export), so put statements inside a fn"
	)
}

// `const NAME = v` (or `const NAME: Type = v`) on one line: rewrites from the keyword
// through `=` to `<NAME...> :=` (port of src/compiler/syntax/parse_decl_item.c).
fn var Parser.try_report_constant_fix(message String) Bool {
	if self.peek_at(1) != TK_IDENT { return false }

	name_start := self.tok_span(self.pos + 1).start.to_int()
	word_span := self.cur_span()
	var n = 2

	while true {
		tk := self.peek_at(n)
		if tk == TK_NEWLINE or tk == TK_EOF { return false }

		if tk == TK_EQ {
			eq_span := self.tok_span(self.pos + n)
			bytes := self.source.view_bytes()
			var hi = eq_span.start.to_int()

			while hi > name_start {
				c := bytes.get(hi - 1)

				if c == 32 or c == 9 or c == 10 or c == 13 {
					hi -= 1
				} else {
					break
				}
			}

			head := self.source.slice(name_start, hi)
			self.error_fix(
				Span(self.file, word_span.start, eq_span.end),
				message,
				f"{head} :=",
			)
			return true
		}

		n += 1
	}
}

fn shift_span(sp Span, delta UInt32) Span {
	return Span(sp.file, sp.start + delta, sp.end + delta)
}

fn shift_diag(d Diagnostic, base_offset Int) Diagnostic {
	if base_offset == 0 { return d.clone() }

	delta := base_offset.to_uint32() or 0
	var out = d.clone()
	out.span = shift_span(out.span, delta)
	if out.has_fix { out.fix_span = shift_span(out.fix_span, delta) }
	return out
}

export fn parse_chunk(file UInt32, source String, base_offset, base_line Int) Ast {
	lexed := lex_strict(file, source, base_line)
	var ast = ast_new()

	if not lexed.diags.is_empty() {
		ast.diags.append(shift_diag(lexed.diags[0], base_offset))
		return ast
	}

	var parser = Parser(
		file,
		source.clone(),
		lexed.tokens,
		0,
		ast,
		false,
		0,
		false,
		0,
		false,
		false,
		false,
		-1,
	)
	parser.skip_newlines()

	while parser.peek() != TK_EOF {
		decl_start := parser.pos
		var exported = false
		export_span := parser.cur_span()

		if parser.peek() == TK_EXPORT {
			exported = true
			parser.pos += 1
		}

		var is_extern = false

		if parser.peek() == TK_EXTERN {
			is_extern = true
			parser.pos += 1
		}

		var opaque = false

		if (
			parser.peek() == TK_IDENT
			and parser.peek_word() == "opaque"
			and (
				parser.peek_at(1) == TK_TYPE
				or parser.peek_at(1) == TK_ENUM
			)
		) {
			opaque = true
			parser.pos += 1
		}

		k := parser.peek()
		is_test := (
			k == TK_TEST
			or k == TK_FIXTURE
			or (k == TK_IDENT and parser.peek_word() == "bench")
		)
		decl_count := parser.ast.decls.length()

		if k == TK_IMPORT {
			d := parser.parse_import()
			if d != AST_NONE { parser.ast.decls.append(d) }
		} else if k == TK_FN {
			d := parser.parse_fn(exported, is_extern)
			if is_extern and parser.peek() == TK_LBRACE {
				parser.error(EXTERN_BODY_MSG)
			}
			if d != AST_NONE { parser.ast.decls.append(d) }
		} else if k == TK_TYPE {
			d := parser.parse_type_decl(exported, is_extern)
			if d != AST_NONE { parser.ast.decls.append(d) }
		} else if k == TK_ENUM {
			d := parser.parse_enum_decl(exported)
			if d != AST_NONE {
				parser.ast.decls.append(d)
			}
		} else if k == TK_INTERFACE {
			d := parser.parse_interface_decl(exported)
			if d != AST_NONE { parser.ast.decls.append(d) }
		} else if (
			k == TK_TEST
			or k == TK_FIXTURE
			or (k == TK_IDENT and parser.peek_word() == "bench")
		) {
			d := parser.parse_test_decl()
			if d != AST_NONE {
				parser.ast.decls.append(d)
			}
		} else if parser.looks_like_const_decl() {
			d := parser.parse_const_decl(exported)
			if d != AST_NONE { parser.ast.decls.append(d) }
		} else {
			parser.report_bad_top_level()
		}

		if not parser.ast.diags.is_empty() { break }

		if exported and (is_test or (k == TK_FN and parser.fn_is_method)) {
			parser.error_at(export_span.clone(), EXPORT_MISUSE_MSG)
			break
		}

		if opaque and parser.ast.decls.length() > decl_count {
			parser.ast.opaque_decls.append(parser.ast.decls[decl_count])
		}
		if is_extern and parser.ast.decls.length() > decl_count {
			parser.ast.extern_decls.append(parser.ast.decls[decl_count])
		}
		if parser.pos <= decl_start { parser.pos = decl_start + 1 }
		parser.skip_newlines()
	}

	if not parser.ast.diags.is_empty() {
		first := shift_diag(parser.ast.diags[0], base_offset)
		parser.ast.diags = [first]
	}

	return parser.ast
}

fn Parser.line_starts() List[Int] {
	bytes := self.source.view_bytes()
	var starts = [0]
	var i = 0

	while i < bytes.length() {
		if bytes.get(i) == 10 { starts.append(i + 1) }
		i += 1
	}

	return starts
}

fn line_number(lines List[Int], offset Int) Int {
	var n = 0
	while n < lines.length() and lines[n] <= offset {
		n += 1
	}
	return if n == 0 { 1 } else { n }
}

fn Parser.indent_of(lines List[Int], line Int) Int {
	if line < 1 or line > lines.length() { return 0 }

	bytes := self.source.view_bytes()
	var i = lines[line - 1]
	var width = 0

	while i < bytes.length() and (bytes.get(i) == 32 or bytes.get(i) == 9) {
		width += 1
		i += 1
	}

	return width
}

fn opener_line_in_diag(msg String) Int {
	opened := msg.index_of("opened at line ")
	if opened == null { return 0 }

	digits := msg.slice(opened + 15, msg.length())
	stop := digits.index_of(":") or digits.length()
	return digits.slice(0, stop).parse_int() or 0
}

// Reconciles recovery diagnostics with the strict full-file parse: one unclosed
// delimiter is reported once at EOF (where the strict parse found it) instead of
// at the next declaration where recovery noticed it.
fn reconcile_partial_diags(first Diagnostic, diags List[Diagnostic]) List[Diagnostic] {
	first_opener := opener_line_in_diag(first.message)
	var out = List[Diagnostic]()
	var covered = false
	var replaced_opener = false

	for d in diags {
		same_opener := (
			first_opener > 0
			and opener_line_in_diag(d.message) == first_opener
		)

		if same_opener {
			covered = true

			if not replaced_opener {
				out.append(first.clone())
				replaced_opener = true
			}

			continue
		}

		if d.span.start == first.span.start { covered = true }
		out.append(d.clone())
	}

	if not covered { out.append(first.clone()) }
	return out.sorted((a, b) => a.span.start.compare(b.span.start))
}

export fn parse(file UInt32, source String) Ast {
	fast := parse_chunk(file, source, 0, 1)
	if fast.diags.is_empty() or unlexable_source(source) { return fast }

	var ast = parse_partial(file, source, fast.diags[0], parse_chunk)
	ast.diags = reconcile_partial_diags(fast.diags[0], ast.diags)
	return ast
}

export fn parse_expr_source(source String) Ast {
	lexed := lex(0, source)
	var ast = ast_new()
	ast.diags.append_all(lexed.diags.clone())

	var parser = Parser(
		0,
		source.clone(),
		lexed.tokens,
		0,
		ast,
		false,
		0,
		false,
		0,
		false,
		false,
		false,
		-1,
	)
	parser.skip_newlines()

	expr := parser.parse_expr(1)
	if expr != AST_NONE {
		parser.ast.decls.append(expr)
	}
	return parser.ast
}
