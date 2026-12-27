// Complete recursive-descent + Pratt parser for current Manuscript syntax.
import (
	Arg, ArmPat, BinOp, CaseDef, Decl, DeclKind, Expr, ExprKind, FieldDef, ImportDecl,
	ImportItem, MapItem, MatchArm, MethodSig, Module, Param, Stmt, StmtKind, TypeParam,
	TypeRef, TypeRefKind, UnaryOp from "./ast.ms",
	DiagBag, Span from "./diag.ms",
	TokKind, Token, decode_byte_lit, decode_escape, lex,
	tok_is_contextual from "./lexer.ms",
)

type Parser {
	file String
	tokens List[Token]
	pos UInt = 0
	next_id UInt32 = 1
}

fn var Parser.alloc_id() UInt32 {
	id := self.next_id
	self.next_id += 1
	return id
}

fn Parser.peek(ahead UInt = 0) &Token {
	idx := self.pos + ahead
	if idx >= self.tokens.length() { return self.tokens[self.tokens.length() - 1] }

	return self.tokens[idx]
}

fn Parser.at(k TokKind) Bool => return self.peek().kind == k

fn Parser.at_end() Bool => return self.peek().kind == TokKind.Eof

fn var Parser.bump() Token {
	t := self.peek().clone()
	if self.pos + 1 < self.tokens.length() { self.pos += 1 }
	return t
}

fn var Parser.skip_nl() Void {
	while self.at(TokKind.Newline) { void self.bump() }
}

fn var Parser.eat(k TokKind) Bool {
	if self.at(k) {
		void self.bump()
		return true
	}

	return false
}

fn var Parser.expect(k TokKind, what &String, var diags &DiagBag) Token {
	if self.at(k) { return self.bump() }

	t := self.peek()
	diags.parse_err(t.span.clone(), f"expected {what}, found '{t.text}'")
	return t.clone()
}

fn var Parser.expect_name(var diags &DiagBag) Token {
	t := self.peek()
	if (
		t.kind == TokKind.Name or t.kind == TokKind.Underscore
		or tok_is_contextual(t.kind)
	) {
		return self.bump()
	}

	diags.parse_err(t.span.clone(), f"expected identifier, found '{t.text}'")
	return t.clone()
}

fn var Parser.expect_ident(var diags &DiagBag) Token {
	t := self.peek()
	if t.kind == TokKind.Name or t.kind == TokKind.Underscore {
		return self.bump()
	}

	diags.parse_err(t.span.clone(), f"expected name, found '{t.text}'")
	return t.clone()
}

fn extract_allow_effects(src &String) List[String] {
	var out = List[String]()

	for line in src.lines() {
		trimmed := line.trim()
		prefix := "// ms: allow_effect "
		if trimmed.starts_with(prefix) {
			out.append(trimmed.slice(prefix.length(), trimmed.length()).trim().clone())
		}
	}

	return out
}

export fn parse(file, src &String, var diags &DiagBag) Module {
	tokens := lex(file, src, diags)
	var p = Parser(file: file.clone(), tokens: tokens)
	var imports = List[ImportDecl]()
	var decls = List[Decl]()
	p.skip_nl()

	while not p.at_end() {
		if p.at(TokKind.KwImport) {
			p.parse_import(imports, diags)
		} else {
			d := p.parse_decl(diags)
			if d != null { decls.append(d) }
		}

		p.skip_nl()
	}

	return Module(
		path: file.clone(), imports: imports, decls: decls,
		allow_effects: extract_allow_effects(src)
	)
}

// ---- Imports ----

fn var Parser.parse_import(var out &List[ImportDecl], var diags &DiagBag) Void {
	sp := self.bump().span

	if self.eat(TokKind.LParen) {
		self.skip_nl()

		while not self.at_end() and not self.at(TokKind.RParen) {
			before := self.pos
			self.parse_import_clause(sp, out, diags)
			void self.eat(TokKind.Comma)
			self.skip_nl()
			if self.pos == before { void self.bump() }
		}

		void self.expect(TokKind.RParen, "')'", diags)
		return
	}

	self.parse_import_clause(sp, out, diags)
}

fn var Parser.parse_import_clause(
	sp &Span, var out &List[ImportDecl], var diags &DiagBag
) Void {
	self.skip_nl()

	if self.at(TokKind.StringLit) {
		path := decode_escape(self.bump().text)
		out.append(
			ImportDecl(
				path: path, namespace_alias: "", items: [], span: sp.clone()
			)
		)
		return
	}

	var items = List[ImportItem]()
	var ns_alias = ""

	while not self.at_end() {
		self.skip_nl()

		nm := self.expect_name(diags)
		if nm.text == "from" and not items.is_empty() {
			break
		}

		var alias = ""

		if self.peek().kind == TokKind.Name and self.peek().text == "as" {
			void self.bump()
			alias = self.expect_name(diags).text
		}

		items.append(ImportItem(name: nm.text, alias: alias, span: nm.span))

		if self.eat(TokKind.Comma) {
			self.skip_nl()

			if self.peek().kind == TokKind.Name and self.peek().text == "from" {
				void self.bump()
				break
			}

			continue
		}

		if self.peek().kind == TokKind.Name and self.peek().text == "from" {
			void self.bump()
			break
		}

		break
	}

	self.skip_nl()

	path_tok := self.expect(TokKind.StringLit, "module path string", diags)
	path := decode_escape(path_tok.text)

	// Handle `import name as alias from "..."` or `import * as ns from "..."`
	if items.length() == 1 and items[0].name == "*" {
		ns_alias = items[0].alias.clone()
		items = []
	}

	out.append(ImportDecl(
		path: path, namespace_alias: ns_alias, items: items,
		span: sp.with_end(path_tok.span)
	))
}

// ---- Type References ----

fn var Parser.parse_type_params(var diags &DiagBag) List[TypeParam] {
	var out = List[TypeParam]()
	if not self.eat(TokKind.LBracket) { return out }

	while not self.at_end() and not self.at(TokKind.RBracket) {
		nm := self.expect_ident(diags)
		var constraints = List[TypeRef]()

		if not self.at(TokKind.Comma) and not self.at(TokKind.RBracket) {
			constraints.append(self.parse_type(diags))
			while self.eat(TokKind.Amp) {
				constraints.append(self.parse_type(diags))
			}
		}

		out.append(TypeParam(name: nm.text, constraints: constraints, span: nm.span))
		if not self.eat(TokKind.Comma) { break }
	}

	void self.expect(TokKind.RBracket, "']'", diags)
	return out
}

fn var Parser.parse_type(var diags &DiagBag) TypeRef {
	first := self.parse_single_type(diags)
	if not self.at(TokKind.Pipe) { return first }

	var parts = [first]
	while self.eat(TokKind.Pipe) {
		parts.append(self.parse_single_type(diags))
	}

	sp := parts[0].span.with_end(parts[parts.length() - 1].span)
	return TypeRef(kind: TypeRefKind.Union(parts), span: sp)
}

fn var Parser.parse_single_type(var diags &DiagBag) TypeRef {
	sp := self.peek().span.clone()

	if self.eat(TokKind.KwVar) {
		void self.eat(TokKind.Amp)

		inner := self.parse_single_type(diags)
		end_sp := sp.with_end(inner.span)
		return TypeRef(kind: TypeRefKind.Borrow(inner, true), span: end_sp)
	}

	if self.eat(TokKind.Amp) {
		inner := self.parse_single_type(diags)
		end_sp := sp.with_end(inner.span)
		return TypeRef(kind: TypeRefKind.Borrow(inner, false), span: end_sp)
	}

	var base = self.parse_atom_type(diags)

	while true {
		if self.eat(TokKind.Question) {
			bsp := base.span.with_end(self.peek().span)
			base = TypeRef(kind: TypeRefKind.Nullable(base), span: bsp)
		} else if self.eat(TokKind.Bang) {
			bsp := base.span.with_end(self.peek().span)
			base = TypeRef(kind: TypeRefKind.Result(base), span: bsp)
		} else {
			break
		}
	}

	return base
}

fn var Parser.parse_atom_type(var diags &DiagBag) TypeRef {
	sp := self.peek().span.clone()

	if self.eat(TokKind.KwFn) {
		void self.expect(TokKind.LParen, "'('", diags)

		var params = List[TypeRef]()

		while not self.at_end() and not self.at(TokKind.RParen) {
			if self.eat(TokKind.KwVar) {
				void self.eat(TokKind.Amp)

				pt := self.parse_type(diags)
				pt_sp := pt.span.clone()
				params.append(TypeRef(kind: TypeRefKind.Borrow(pt, true), span: pt_sp))
			} else {
				params.append(self.parse_type(diags))
			}

			if not self.eat(TokKind.Comma) { break }
		}

		void self.expect(TokKind.RParen, "')'", diags)

		ret := self.parse_type(diags)
		rsp := sp.with_end(ret.span)
		return TypeRef(kind: TypeRefKind.FnType(params, ret), span: rsp)
	}

	if self.eat(TokKind.LBracket) {
		elem := self.parse_type(diags)
		var sz = 0

		if self.eat(TokKind.Comma) or self.eat(TokKind.Colon) {
			n := self.expect(TokKind.Number, "array size", diags)
			sz = n.text.parse_int() or 0
		}

		end := self.expect(TokKind.RBracket, "']'", diags)
		return TypeRef(kind: TypeRefKind.Array(elem, sz), span: sp.with_end(end.span))
	}

	if self.eat(TokKind.KwVoid) {
		return TypeRef(kind: TypeRefKind.Named("Void", []), span: sp)
	}

	var name = self.expect_name(diags).text
	while self.eat(TokKind.Dot) {
		name += "." + self.expect_name(diags).text
	}

	var args = List[TypeRef]()

	if self.eat(TokKind.LBracket) {
		while not self.at_end() and not self.at(TokKind.RBracket) {
			args.append(self.parse_type(diags))
			if not self.eat(TokKind.Comma) { break }
		}

		void self.expect(TokKind.RBracket, "']'", diags)
	}

	return TypeRef(kind: TypeRefKind.Named(name, args), span: sp)
}

// ---- Declarations ----

fn var Parser.parse_decl(var diags &DiagBag) Decl? {
	sp := self.peek().span.clone()
	var is_export = self.eat(TokKind.KwExport)
	var is_extern = self.eat(TokKind.KwExtern)
	var is_opaque = false

	if self.peek().kind == TokKind.Name and self.peek().text == "opaque" {
		is_opaque = true
		void self.bump()
	}

	if not is_export and self.eat(TokKind.KwExport) { is_export = true }
	if not is_extern and self.eat(TokKind.KwExtern) { is_extern = true }
	if self.at(TokKind.KwFn) {
		return self.parse_fn_decl(sp, is_export, is_extern, diags)
	}
	if self.at(TokKind.KwType) {
		return self.parse_type_decl(sp, is_export, is_extern, is_opaque, diags)
	}
	if self.at(TokKind.KwEnum) {
		return self.parse_enum_decl(sp, is_export, is_opaque, diags)
	}
	if self.at(TokKind.KwInterface) {
		return self.parse_interface_decl(sp, is_export, diags)
	}

	if self.at(TokKind.KwTest) {
		void self.bump()

		nm := decode_escape(self.expect(TokKind.StringLit, "test name", diags).text)
		var body = self.parse_block(diags)
		return Decl(id: self.alloc_id(), kind: DeclKind.TestDef(nm, body), span: sp)
	}

	if (
		self.peek().kind == TokKind.Name and self.peek().text == "bench"
		and self.peek(1).kind == TokKind.StringLit
	) {
		void self.bump()

		nm := decode_escape(self.bump().text)
		var body = self.parse_block(diags)
		return Decl(id: self.alloc_id(), kind: DeclKind.BenchDef(nm, body), span: sp)
	}

	// Top-level constant: `NAME Type := expr` or `NAME := expr`
	if self.at(TokKind.Name) {
		nm := self.bump()
		var ty TypeRef? = null
		if not self.at(TokKind.ColonAssign) and not self.at(TokKind.Assign) {
			ty = self.parse_type(diags)
		}
		if not self.eat(TokKind.ColonAssign) {
			void self.expect(TokKind.Assign, "':='", diags)
		}

		val := self.parse_expr(0, diags)
		csp := sp.with_end(val.span)
		return Decl(
			id: self.alloc_id(), kind: DeclKind.ConstDef(nm.text, ty, val, is_export),
			span: csp
		)
	}

	t := self.bump()
	diags.parse_err(t.span, f"unexpected token '{t.text}' at top level")
	return null
}

fn var Parser.parse_params(var diags &DiagBag) List[Param] {
	var params = List[Param]()
	void self.expect(TokKind.LParen, "'('", diags)

	while not self.at_end() and not self.at(TokKind.RParen) {
		// Group of names sharing a type: `a, b, c Int` or `var x &T` or `own x T`
		var group_names = List[Token]()
		var group_var = List[Bool]()
		var group_own = List[Bool]()

		while not self.at_end() and not self.at(TokKind.RParen) {
			var is_v = self.eat(TokKind.KwVar)
			var is_o = false

			if (
				self.peek().kind == TokKind.Name and self.peek().text == "own"
				and self.peek(1).kind == TokKind.Name
			) {
				is_o = true
				void self.bump()
			}

			nm := self.expect_name(diags)
			group_names.append(nm)
			group_var.append(is_v)
			group_own.append(is_o)

			if self.at(TokKind.Comma) {
				// Peek ahead: if next-next is `,`, `:`, or `)` or another name before
				// type In Manuscript `a, b Int` has Comma right after name with no type
				// yet.
				void self.bump()
				continue
			}

			break
		}

		ty := self.parse_type(diags)
		var def_val Expr? = null
		if self.eat(TokKind.Assign) {
			def_val = self.parse_expr(0, diags)
		}

		for i in 0..group_names.length() {
			var dv Expr? = null

			if i + 1 == group_names.length() {
				dv = def_val
				def_val = null
			}

			params.append(Param(
				name: group_names[i].text.clone(), ty: ty.clone(), is_var: group_var[i],
				is_own: group_own[i], default_val: dv, span: group_names[i].span.clone()
			))
		}

		if not self.eat(TokKind.Comma) { break }
	}

	void self.expect(TokKind.RParen, "')'", diags)
	return params
}

fn var Parser.parse_fn_decl(
	sp &Span, is_export, is_extern Bool, var diags &DiagBag
) Decl {
	void self.bump()  // 'fn'

	var recv_var = false
	var recv_hold = false
	var recv_own = false

	while true {
		if self.eat(TokKind.KwVar) {
			recv_var = true
		} else if (
			self.peek().kind == TokKind.Name
			and (self.peek().text == "hold" or self.peek().text == "close")
			and self.peek(1).kind == TokKind.Name
		) {
			recv_hold = true
			void self.bump()
		} else if (
			self.peek().kind == TokKind.Name
			and (self.peek().text == "own" or self.peek().text == "move")
			and self.peek(1).kind == TokKind.Name
		) {
			recv_own = true
			void self.bump()
		} else {
			break
		}
	}

	first := self.expect_name(diags).text
	var receiver = ""
	var recv_tparams = List[String]()
	var name = first

	// Check for receiver: `Type.method` or `Type[T, U: Bound].method`
	if self.at(TokKind.LBracket) {
		saved := self.pos
		var tnames = List[String]()
		void self.bump()

		var ok_recv = true
		var probe = DiagBag()

		while not self.at_end() and not self.at(TokKind.RBracket) {
			if self.at(TokKind.Name) {
				tnames.append(self.bump().text)
				if self.eat(TokKind.Colon) {
					void self.parse_type(probe)
				}
				if not self.eat(TokKind.Comma) { break }
			} else {
				ok_recv = false
				break
			}
		}

		if ok_recv and self.eat(TokKind.RBracket) and self.eat(TokKind.Dot) {
			receiver = name
			recv_tparams = tnames
			name = self.expect_name(diags).text
		} else {
			self.pos = saved
		}
	} else if self.eat(TokKind.Dot) {
		receiver = name
		name = self.expect_name(diags).text
	}

	tparams := self.parse_type_params(diags)
	params := self.parse_params(diags)
	var ret TypeRef? = null
	if (
		not self.at(TokKind.LBrace) and not self.at(TokKind.FatArrow)
		and not self.at(TokKind.Newline) and not self.at_end()
	) {
		ret = self.parse_type(diags)
	}

	var body = List[Stmt]()

	if self.eat(TokKind.FatArrow) {
		s := self.parse_inline_stmt_or_return(diags)
		body.append(s)
	} else if self.at(TokKind.LBrace) {
		body = self.parse_block(diags)
	}

	return Decl(
		id: self.alloc_id(),
		kind: DeclKind.Fn(
			name, receiver, recv_tparams, recv_var, recv_hold, recv_own, tparams,
			params, ret, body, is_export, is_extern
		),
		span: sp.clone(),
	)
}

fn var Parser.parse_field_list(var diags &DiagBag, end_tok TokKind) List[FieldDef] {
	var fields = List[FieldDef]()
	self.skip_nl()

	while not self.at_end() and not self.at(end_tok) {
		before := self.pos
		var names = List[Token]()

		while not self.at_end() and not self.at(end_tok) {
			names.append(self.expect_name(diags))
			if self.eat(TokKind.Comma) { continue }

			break
		}

		ty := self.parse_type(diags)
		var def_val Expr? = null
		if self.eat(TokKind.Assign) {
			def_val = self.parse_expr(0, diags)
		}

		for i in 0..names.length() {
			var dv Expr? = null

			if i + 1 == names.length() {
				dv = def_val
				def_val = null
			}

			fields.append(FieldDef(
				name: names[i].text.clone(), ty: ty.clone(), default_val: dv,
				span: names[i].span.clone()
			))
		}

		void self.eat(TokKind.Comma)
		self.skip_nl()
		if self.pos == before { void self.bump() }
	}

	return fields
}

fn var Parser.parse_type_decl(
	sp &Span, is_export, is_extern, is_opaque Bool, var diags &DiagBag
) Decl {
	void self.bump()  // 'type'

	nm := self.expect_ident(diags).text
	tparams := self.parse_type_params(diags)
	var fields = List[FieldDef]()

	if self.eat(TokKind.LBrace) {
		fields = self.parse_field_list(diags, TokKind.RBrace)
		void self.expect(TokKind.RBrace, "'}'", diags)
	} else if self.eat(TokKind.Assign) {
		void self.parse_type(diags)
	}

	return Decl(
		id: self.alloc_id(),
		kind: DeclKind.TypeDef(nm, tparams, fields, is_export, is_extern, is_opaque),
		span: sp.clone()
	)
}

fn var Parser.parse_enum_decl(
	sp &Span, is_export, is_opaque Bool, var diags &DiagBag
) Decl {
	void self.bump()  // 'enum'

	nm := self.expect_ident(diags).text
	tparams := self.parse_type_params(diags)
	var cases = List[CaseDef]()
	void self.expect(TokKind.LBrace, "'{'", diags)
	self.skip_nl()

	while not self.at_end() and not self.at(TokKind.RBrace) {
		before := self.pos
		cname := self.expect_name(diags)
		var cfields = List[FieldDef]()

		if self.eat(TokKind.LParen) {
			cfields = self.parse_field_list(diags, TokKind.RParen)
			void self.expect(TokKind.RParen, "')'", diags)
		}

		cases.append(CaseDef(name: cname.text, fields: cfields, span: cname.span))
		void self.eat(TokKind.Comma)
		self.skip_nl()
		if self.pos == before { void self.bump() }
	}

	void self.expect(TokKind.RBrace, "'}'", diags)
	return Decl(
		id: self.alloc_id(),
		kind: DeclKind.EnumDef(nm, tparams, cases, is_export, is_opaque),
		span: sp.clone()
	)
}

fn var Parser.parse_interface_decl(sp &Span, is_export Bool, var diags &DiagBag) Decl {
	void self.bump()  // 'interface'

	nm := self.expect_ident(diags).text
	tparams := self.parse_type_params(diags)
	var methods = List[MethodSig]()
	void self.expect(TokKind.LBrace, "'{'", diags)
	self.skip_nl()

	while not self.at_end() and not self.at(TokKind.RBrace) {
		before := self.pos
		msp := self.peek().span.clone()
		var is_v = false
		var is_h = false
		var is_o = false

		while true {
			if self.eat(TokKind.KwVar) {
				is_v = true
			} else if (
				self.peek().kind == TokKind.Name
				and (self.peek().text == "hold" or self.peek().text == "close")
			) {
				is_h = true
				void self.bump()
			} else if (
				self.peek().kind == TokKind.Name
				and (self.peek().text == "own" or self.peek().text == "move")
			) {
				is_o = true
				void self.bump()
			} else {
				break
			}
		}

		void self.expect(TokKind.KwFn, "'fn'", diags)
		if self.eat(TokKind.KwVar) { is_v = true }

		if self.peek().kind == TokKind.Name and self.peek().text == "hold" {
			is_h = true
			void self.bump()
		}

		if (
			self.peek().kind == TokKind.Name
			and (self.peek().text == "own" or self.peek().text == "move")
		) {
			is_o = true
			void self.bump()
		}

		mname := self.expect_name(diags).text
		mtparams := self.parse_type_params(diags)
		mparams := self.parse_params(diags)
		var mret TypeRef? = null
		if not self.at(TokKind.Newline) and not self.at(TokKind.RBrace) {
			mret = self.parse_type(diags)
		}
		methods.append(MethodSig(
			name: mname, type_params: mtparams, params: mparams, ret: mret,
			is_var: is_v, is_hold: is_h, is_own: is_o, span: msp
		))
		self.skip_nl()
		if self.pos == before { void self.bump() }
	}

	void self.expect(TokKind.RBrace, "'}'", diags)
	return Decl(
		id: self.alloc_id(),
		kind: DeclKind.InterfaceDef(nm, tparams, methods, is_export), span: sp.clone()
	)
}

// ---- Statements ----

fn var Parser.parse_block(var diags &DiagBag) List[Stmt] {
	var stmts = List[Stmt]()
	void self.expect(TokKind.LBrace, "'{'", diags)
	self.skip_nl()

	while not self.at_end() and not self.at(TokKind.RBrace) {
		before := self.pos
		stmts.append(self.parse_stmt(diags))
		self.skip_nl()
		if self.pos == before { void self.bump() }
	}

	void self.expect(TokKind.RBrace, "'}'", diags)
	return stmts
}

fn var Parser.parse_inline_stmt_or_return(var diags &DiagBag) Stmt {
	if self.at(TokKind.KwReturn) { return self.parse_stmt(diags) }

	if self.at(TokKind.LBrace) {
		var body = self.parse_block(diags)
		if body.length() == 1 {
			return (
				body.pop()
				or Stmt(
					id: self.alloc_id(), kind: StmtKind.BreakStmt,
					span: self.peek().span.clone()
				)
			)
		}

		sp := self.peek().span.clone()
		return Stmt(
			id: self.alloc_id(),
			kind: StmtKind.IfStmt(
				Expr(
					id: self.alloc_id(), kind: ExprKind.BoolLit(true), span: sp.clone()
				),
				"",
				body,
				[],
			),
			span: sp,
		)
	}

	e := self.parse_expr(0, diags)
	esp := e.span.clone()
	return Stmt(id: self.alloc_id(), kind: StmtKind.Return(e), span: esp)
}

fn var Parser.parse_stmt(var diags &DiagBag) Stmt {
	sp := self.peek().span.clone()

	if self.eat(TokKind.KwReturn) {
		if self.at(TokKind.Newline) or self.at(TokKind.RBrace) or self.at_end() {
			return Stmt(id: self.alloc_id(), kind: StmtKind.Return(null), span: sp)
		}

		val := self.parse_expr(0, diags)
		vsp := sp.with_end(val.span)
		return Stmt(id: self.alloc_id(), kind: StmtKind.Return(val), span: vsp)
	}

	if self.eat(TokKind.KwBreak) {
		return Stmt(id: self.alloc_id(), kind: StmtKind.BreakStmt, span: sp)
	}
	if self.eat(TokKind.KwContinue) {
		return Stmt(id: self.alloc_id(), kind: StmtKind.ContinueStmt, span: sp)
	}
	if self.at(TokKind.KwIf) {
		return self.parse_if_stmt(diags)
	}

	if self.eat(TokKind.KwWhile) {
		cond := self.parse_expr(0, diags)
		var body = self.parse_block(diags)
		return Stmt(id: self.alloc_id(), kind: StmtKind.WhileStmt(cond, body), span: sp)
	}

	if self.eat(TokKind.KwFor) {
		v1 := self.expect_name(diags).text
		v2 := if self.eat(TokKind.Comma) { self.expect_name(diags).text } else { "" }
		void self.expect(TokKind.KwIn, "'in'", diags)

		iter := self.parse_expr(0, diags)
		var body = self.parse_block(diags)
		return Stmt(
			id: self.alloc_id(), kind: StmtKind.ForStmt(v1, v2, iter, body), span: sp
		)
	}

	if self.eat(TokKind.KwVar) {
		if self.eat(TokKind.LBrace) {
			names := self.parse_destructure_names(TokKind.RBrace, diags)
			void self.expect(TokKind.Assign, "'='", diags)

			val := self.parse_expr(0, diags)
			return Stmt(
				id: self.alloc_id(), kind: StmtKind.Destructure(names, val, true),
				span: sp
			)
		}

		nm := self.expect_name(diags).text
		var ty TypeRef? = null
		if not self.at(TokKind.Assign) { ty = self.parse_type(diags) }
		void self.expect(TokKind.Assign, "'='", diags)

		val := self.parse_expr(0, diags)
		return Stmt(
			id: self.alloc_id(), kind: StmtKind.Bind(nm, ty, val, true), span: sp
		)
	}

	if self.eat(TokKind.KwVoid) {
		e := self.parse_expr(0, diags)
		return Stmt(id: self.alloc_id(), kind: StmtKind.ExprStmt(e, true), span: sp)
	}

	// Check immutable binding: `name := expr`, `name Type := expr`, `{a, b} := expr`
	if self.at(TokKind.Name) or self.at(TokKind.Underscore) {
		if self.peek(1).kind == TokKind.ColonAssign {
			nm := self.bump().text
			void self.bump()

			val := self.parse_expr(0, diags)
			return Stmt(
				id: self.alloc_id(), kind: StmtKind.Bind(nm, null, val, false), span: sp
			)
		}

		// Typed immutable binding: `name Type := expr`
		saved := self.pos
		nm := self.bump().text

		if self.looks_like_type_start() {
			var probe = DiagBag()
			ty := self.parse_type(probe)

			if not probe.has_errors() and self.eat(TokKind.ColonAssign) {
				val := self.parse_expr(0, diags)
				return Stmt(
					id: self.alloc_id(), kind: StmtKind.Bind(nm, ty, val, false),
					span: sp
				)
			}
		}

		self.pos = saved
	}

	if self.at(TokKind.LBrace) {
		saved := self.pos
		void self.bump()

		var probe = DiagBag()
		names := self.parse_destructure_names(TokKind.RBrace, probe)

		if not probe.has_errors() and self.eat(TokKind.ColonAssign) {
			val := self.parse_expr(0, diags)
			return Stmt(
				id: self.alloc_id(), kind: StmtKind.Destructure(names, val, false),
				span: sp
			)
		}

		self.pos = saved
	}

	lhs := self.parse_expr(0, diags)
	assign_op := self.take_assign_op()

	if assign_op != null or self.eat(TokKind.Assign) {
		rhs := self.parse_expr(0, diags)
		rsp := sp.with_end(rhs.span)
		return Stmt(
			id: self.alloc_id(), kind: StmtKind.Assign(lhs, assign_op, rhs), span: rsp
		)
	}

	lsp := lhs.span.clone()
	return Stmt(id: self.alloc_id(), kind: StmtKind.ExprStmt(lhs, false), span: lsp)
}

fn var Parser.parse_destructure_names(
	end_tok TokKind, var diags &DiagBag
) List[String] {
	var names = List[String]()

	while not self.at_end() and not self.at(end_tok) {
		names.append(self.expect_name(diags).text)
		if not self.eat(TokKind.Comma) { break }
	}

	void self.expect(end_tok, "'}'", diags)
	return names
}

fn Parser.looks_like_type_start() Bool {
	return match self.peek().kind {
		Name | Amp | KwVar | KwFn | LBracket | KwVoid => true
		_ => false
	}
}

fn var Parser.take_assign_op() BinOp? {
	op BinOp? := match self.peek().kind {
		PlusEq => BinOp.Add
		MinusEq => BinOp.Sub
		StarEq => BinOp.Mul
		SlashEq => BinOp.Div
		PercentEq => BinOp.Rem
		AmpEq => BinOp.BitAnd
		PipeEq => BinOp.BitOr
		CaretEq => BinOp.BitXor
		ShlEq => BinOp.Shl
		ShrEq => BinOp.Shr
		UshrEq => BinOp.Ushr
		_ => null
	}

	if op != null { void self.bump() }
	return op
}

fn var Parser.parse_if_stmt(var diags &DiagBag) Stmt {
	sp := self.bump().span  // 'if'
	var bind_name = ""

	if (
		(self.at(TokKind.Name) or self.at(TokKind.Underscore))
		and self.peek(1).kind == TokKind.ColonAssign
	) {
		bind_name = self.bump().text
		void self.bump()
	}

	cond := self.parse_expr(0, diags)
	then_body := self.parse_block(diags)
	var else_body = List[Stmt]()

	if self.eat(TokKind.KwElse) {
		if self.at(TokKind.KwIf) {
			else_body.append(self.parse_if_stmt(diags))
		} else {
			else_body = self.parse_block(diags)
		}
	}

	return Stmt(
		id: self.alloc_id(),
		kind: StmtKind.IfStmt(cond, bind_name, then_body, else_body), span: sp
	)
}

// ---- Expressions (Pratt parser) ----

fn binop_prec(k TokKind) Int {
	return match k {
		KwOr => 1
		KwAnd => 2
		EqEq | NotEq | Lt | Le | Gt | Ge => 4
		DotDot | DotDotEq => 5
		Pipe => 6
		Caret => 7
		Amp => 8
		Shl | Shr | Ushr => 9
		Plus | Minus => 10
		Star | Slash | Percent => 11
		_ => 0
	}
}

fn tok_to_binop(k TokKind) BinOp {
	return match k {
		Plus => BinOp.Add
		Minus => BinOp.Sub
		Star => BinOp.Mul
		Slash => BinOp.Div
		Percent => BinOp.Rem
		Amp => BinOp.BitAnd
		Pipe => BinOp.BitOr
		Caret => BinOp.BitXor
		Shl => BinOp.Shl
		Shr => BinOp.Shr
		Ushr => BinOp.Ushr
		EqEq => BinOp.Eq
		NotEq => BinOp.Ne
		Lt => BinOp.Lt
		Le => BinOp.Le
		Gt => BinOp.Gt
		Ge => BinOp.Ge
		KwAnd => BinOp.And
		KwOr => BinOp.Or
		DotDotEq => BinOp.RangeInc
		_ => BinOp.Range
	}
}

fn var Parser.parse_expr(min_prec Int, var diags &DiagBag) Expr {
	var lhs = self.parse_prefix(diags)

	while true {
		if self.at(TokKind.KwOr) and min_prec <= 1 {
			// `a or b` serves as both boolean OR and nullable fallback; resolved in checker.
			void self.bump()

			rhs := self.parse_expr(2, diags)
			esp := lhs.span.with_end(rhs.span)
			lhs = Expr(
				id: self.alloc_id(), kind: ExprKind.Binary(BinOp.Or, lhs, rhs),
				span: esp
			)
			continue
		}

		prec := binop_prec(self.peek().kind)
		if prec == 0 or prec < min_prec { break }

		op_tok := self.bump()
		op := tok_to_binop(op_tok.kind)
		rhs := self.parse_expr(prec + 1, diags)
		esp := lhs.span.with_end(rhs.span)
		lhs = Expr(id: self.alloc_id(), kind: ExprKind.Binary(op, lhs, rhs), span: esp)
	}

	return lhs
}

fn var Parser.parse_prefix(var diags &DiagBag) Expr {
	sp := self.peek().span.clone()

	if self.eat(TokKind.Minus) {
		e := self.parse_prefix(diags)
		esp := sp.with_end(e.span)
		return Expr(
			id: self.alloc_id(), kind: ExprKind.Unary(UnaryOp.Neg, e), span: esp
		)
	}

	if self.eat(TokKind.KwNot) {
		e := self.parse_expr(3, diags)
		esp := sp.with_end(e.span)
		return Expr(
			id: self.alloc_id(), kind: ExprKind.Unary(UnaryOp.Not, e), span: esp
		)
	}

	if self.eat(TokKind.Tilde) {
		e := self.parse_prefix(diags)
		esp := sp.with_end(e.span)
		return Expr(
			id: self.alloc_id(), kind: ExprKind.Unary(UnaryOp.BitNot, e), span: esp
		)
	}

	atom := self.parse_primary(diags)
	return self.parse_postfix(atom, diags)
}

fn var Parser.parse_postfix(expr Expr, var diags &DiagBag) Expr {
	var cur = expr

	while true {
		if self.eat(TokKind.Question) {
			csp := cur.span.clone()
			cur = Expr(
				id: self.alloc_id(), kind: ExprKind.Unary(UnaryOp.Try, cur), span: csp
			)
		} else if self.eat(TokKind.Dot) {
			field := self.expect_name(diags)
			csp := cur.span.with_end(field.span)
			cur = Expr(
				id: self.alloc_id(), kind: ExprKind.Member(cur, field.text), span: csp
			)
		} else if self.at(TokKind.LParen) {
			args := self.parse_call_args(diags)
			csp := cur.span.clone()
			cur = Expr(
				id: self.alloc_id(), kind: ExprKind.Call(cur, [], args), span: csp
			)
		} else if self.at(TokKind.LBracket) {
			// Disambiguate generic call `foo[T](args)` vs index `xs[i]`
			saved := self.pos
			var probe = DiagBag()
			void self.bump()

			var targs = List[TypeRef]()

			while not self.at_end() and not self.at(TokKind.RBracket) {
				targs.append(self.parse_type(probe))
				if not self.eat(TokKind.Comma) { break }
			}

			if (
				not probe.has_errors() and self.eat(TokKind.RBracket)
				and self.at(TokKind.LParen)
			) {
				args := self.parse_call_args(diags)
				csp := cur.span.clone()
				cur = Expr(
					id: self.alloc_id(), kind: ExprKind.Call(cur, targs, args),
					span: csp
				)
			} else {
				self.pos = saved
				void self.bump()

				idx := self.parse_expr(0, diags)
				end := self.expect(TokKind.RBracket, "']'", diags)
				csp := cur.span.with_end(end.span)
				cur = Expr(
					id: self.alloc_id(), kind: ExprKind.Index(cur, idx), span: csp
				)
			}
		} else {
			break
		}
	}

	return cur
}

fn var Parser.parse_call_args(var diags &DiagBag) List[Arg] {
	var args = List[Arg]()
	void self.expect(TokKind.LParen, "'('", diags)

	while not self.at_end() and not self.at(TokKind.RParen) {
		sp := self.peek().span.clone()
		var label = ""

		if (
			(self.at(TokKind.Name) or tok_is_contextual(self.peek().kind))
			and self.peek(1).kind == TokKind.Colon
		) {
			label = self.bump().text
			void self.bump()
		}

		val := self.parse_expr(0, diags)
		args.append(Arg(label: label, value: val, span: sp))
		if not self.eat(TokKind.Comma) { break }
	}

	void self.expect(TokKind.RParen, "')'", diags)
	return args
}

fn Parser.is_paren_lambda() Bool {
	if not self.at(TokKind.LParen) { return false }

	var depth = 0
	var i UInt = 0

	while self.pos + i < self.tokens.length() {
		k := self.peek(i).kind
		if k == TokKind.LParen { depth += 1 }

		if k == TokKind.RParen {
			depth -= 1
			if depth == 0 { return self.peek(i + 1).kind == TokKind.FatArrow }
		}

		i += 1
	}

	return false
}

fn var Parser.parse_lambda_body(var diags &DiagBag) List[Stmt] {
	if self.at(TokKind.LBrace) { return self.parse_block(diags) }
	return [self.parse_inline_stmt_or_return(diags)]
}

fn var Parser.parse_primary(var diags &DiagBag) Expr {
	sp := self.peek().span.clone()

	// Single-param arrow lambda: `x => expr` or `var x => expr`
	if (
		(self.at(TokKind.Name) or self.at(TokKind.Underscore))
		and self.peek(1).kind == TokKind.FatArrow
	) {
		nm := self.bump()
		void self.bump()

		body := self.parse_lambda_body(diags)
		return Expr(
			id: self.alloc_id(),
			kind: ExprKind.Lambda(
				[Param(name: nm.text, ty: null, span: nm.span)], null, body
			),
			span: sp,
		)
	}

	if (
		self.at(TokKind.KwVar) and self.peek(1).kind == TokKind.Name
		and self.peek(2).kind == TokKind.FatArrow
	) {
		void self.bump()

		nm := self.bump()
		void self.bump()

		body := self.parse_lambda_body(diags)
		return Expr(
			id: self.alloc_id(),
			kind: ExprKind.Lambda(
				[Param(name: nm.text, ty: null, is_var: true, span: nm.span)], null,
				body
			),
			span: sp,
		)
	}

	// Multi-param arrow lambda: `(a, var b) => ...`
	if self.is_paren_lambda() {
		void self.bump()  // '('

		var params = List[Param]()

		while not self.at_end() and not self.at(TokKind.RParen) {
			is_v := self.eat(TokKind.KwVar)
			nm := self.expect_name(diags)
			var ty TypeRef? = null
			if not self.at(TokKind.Comma) and not self.at(TokKind.RParen) {
				ty = self.parse_type(diags)
			}
			params.append(Param(name: nm.text, ty: ty, is_var: is_v, span: nm.span))
			if not self.eat(TokKind.Comma) { break }
		}

		void self.expect(TokKind.RParen, "')'", diags)
		void self.expect(TokKind.FatArrow, "'=>'", diags)

		body := self.parse_lambda_body(diags)
		return Expr(
			id: self.alloc_id(), kind: ExprKind.Lambda(params, null, body), span: sp
		)
	}

	if self.eat(TokKind.KwFn) {
		params := self.parse_params(diags)
		var ret TypeRef? = null
		if not self.at(TokKind.LBrace) and not self.at(TokKind.FatArrow) {
			ret = self.parse_type(diags)
		}
		void self.eat(TokKind.FatArrow)

		body := self.parse_lambda_body(diags)
		return Expr(
			id: self.alloc_id(), kind: ExprKind.Lambda(params, ret, body), span: sp
		)
	}

	if self.at(TokKind.KwMatch) {
		return self.parse_match_expr(diags)
	}

	if self.at(TokKind.KwIf) {
		s := self.parse_if_stmt(diags)

		return match s.kind {
			IfStmt(cond, bind_name, then_b, else_b) => Expr(
				id: self.alloc_id(),
				kind: ExprKind.IfExpr(cond, bind_name, then_b, else_b), span: sp
			)
			_ => Expr(id: self.alloc_id(), kind: ExprKind.VoidLit, span: sp)
		}
	}

	t := self.bump()

	return match t.kind {
		Number => if t.text.contains(
			"."
		) or t.text.contains("e") or t.text.contains("E") {
			Expr(id: self.alloc_id(), kind: ExprKind.FloatLit(t.text), span: sp)
		} else {
			Expr(id: self.alloc_id(), kind: ExprKind.IntLit(t.text), span: sp)
		}
		ByteLit => Expr(
			id: self.alloc_id(), kind: ExprKind.ByteLit(decode_byte_lit(t.text)),
			span: sp
		)
		KwTrue => Expr(id: self.alloc_id(), kind: ExprKind.BoolLit(true), span: sp)
		KwFalse => Expr(id: self.alloc_id(), kind: ExprKind.BoolLit(false), span: sp)
		KwVoid => Expr(id: self.alloc_id(), kind: ExprKind.VoidLit, span: sp)
		KwSelf => Expr(id: self.alloc_id(), kind: ExprKind.SelfRef, span: sp)
		StringLit => Expr(
			id: self.alloc_id(), kind: ExprKind.StrLit(decode_escape(t.text)), span: sp
		)
		RawStringLit => Expr(
			id: self.alloc_id(), kind: ExprKind.StrLit(t.text), span: sp
		)
		FStringLit => self.parse_fstring(t.text, sp, diags)
		Name => if t.text == "null" {
			Expr(id: self.alloc_id(), kind: ExprKind.NullLit, span: sp)
		} else {
			Expr(id: self.alloc_id(), kind: ExprKind.Name(t.text), span: sp)
		}
		LParen => {
			inner := self.parse_expr(0, diags)
			void self.expect(TokKind.RParen, "')'", diags)
			inner
		}
		LBracket => {
			var items = List[Expr]()

			while not self.at_end() and not self.at(TokKind.RBracket) {
				items.append(self.parse_expr(0, diags))
				if not self.eat(TokKind.Comma) { break }
			}

			void self.expect(TokKind.RBracket, "']'", diags)
			Expr(id: self.alloc_id(), kind: ExprKind.ListLit(items), span: sp)
		}
		LBrace => {
			var entries = List[MapItem]()
			self.skip_nl()

			while not self.at_end() and not self.at(TokKind.RBrace) {
				k := self.parse_expr(0, diags)
				void self.expect(TokKind.Colon, "':'", diags)

				v := self.parse_expr(0, diags)
				entries.append(MapItem(key: k, val: v))
				void self.eat(TokKind.Comma)
				self.skip_nl()
			}

			void self.expect(TokKind.RBrace, "'}'", diags)
			Expr(id: self.alloc_id(), kind: ExprKind.MapLit(entries), span: sp)
		}
		_ => {
			diags.parse_err(t.span, f"expected expression, found '{t.text}'")
			Expr(id: self.alloc_id(), kind: ExprKind.VoidLit, span: sp)
		}
	}
}

fn var Parser.parse_fstring(raw &String, sp &Span, var diags &DiagBag) Expr {
	var parts = List[String]()
	var exprs = List[Expr]()
	var cur = ""
	bytes := raw.view_bytes()
	var i UInt = 0

	while i < bytes.length() {
		b := bytes[i]

		if b == b'\\' and i + 1 < bytes.length() {
			cur += decode_escape(raw.slice(i, i + 2))
			i += 2
			continue
		}

		if b == b'{' {
			if i + 1 < bytes.length() and bytes[i + 1] == b'{' {
				cur += "{"
				i += 2
				continue
			}

			parts.append(cur)
			cur = ""
			i += 1

			expr_start := i
			var depth = 1
			var in_str = false

			while i < bytes.length() and depth > 0 {
				c := bytes[i]

				if in_str {
					if c == b'\\' and i + 1 < bytes.length() {
						i += 2
						continue
					}

					if c == b'"' { in_str = false }
				} else {
					if c == b'"' { in_str = true }
					if c == b'{' { depth += 1 }
					if c == b'}' { depth -= 1 }
				}

				if depth > 0 { i += 1 }
			}

			sub_src := raw.slice(expr_start, i)
			sub_toks := lex(self.file, sub_src, diags)
			var sub_p = Parser(
				file: self.file.clone(), tokens: sub_toks, next_id: self.next_id
			)
			e := sub_p.parse_expr(0, diags)
			self.next_id = sub_p.next_id
			exprs.append(e)
			if i < bytes.length() and bytes[i] == b'}' { i += 1 }
			continue
		}

		if b == b'}' and i + 1 < bytes.length() and bytes[i + 1] == b'}' {
			cur += "}"
			i += 2
			continue
		}

		cur += raw.slice(i, i + 1)
		i += 1
	}

	parts.append(cur)
	return Expr(
		id: self.alloc_id(), kind: ExprKind.FStr(parts, exprs), span: sp.clone()
	)
}

// ---- Match expressions (with | or-patterns and .. / ..= ranges) ----

fn var Parser.parse_arm_pat(var diags &DiagBag) ArmPat {
	sp := self.peek().span.clone()
	if self.eat(TokKind.Underscore) {
		return ArmPat(expr: null, range_end: null, is_wild: true, span: sp)
	}

	// Literal or negative literal, optionally followed by `..` or `..=`
	k := self.peek().kind

	is_lit := match k {
		Number | ByteLit | KwTrue | KwFalse | StringLit | RawStringLit => true
		Minus => self.peek(1).kind == TokKind.Number
		_ => false
	}

	if is_lit {
		lo := self.parse_expr(7, diags)

		if self.at(TokKind.DotDot) or self.at(TokKind.DotDotEq) {
			inc := self.bump().kind == TokKind.DotDotEq
			hi := self.parse_expr(7, diags)
			return ArmPat(
				expr: lo, range_end: hi, range_inc: inc, span: sp.with_end(hi.span)
			)
		}

		return ArmPat(expr: lo, range_end: null, span: lo.span.clone())
	}

	// Case / type path with optional bindings `Case(a, b)` or bare name
	first := self.expect_name(diags)
	var path = Expr(
		id: self.alloc_id(), kind: ExprKind.Name(first.text.clone()),
		span: first.span.clone()
	)

	while self.eat(TokKind.Dot) {
		mem := self.expect_name(diags)
		path = Expr(
			id: self.alloc_id(), kind: ExprKind.Member(path, mem.text),
			span: sp.with_end(mem.span)
		)
	}

	var bindings = List[String]()
	var is_bare = false

	if self.eat(TokKind.LParen) {
		while not self.at_end() and not self.at(TokKind.RParen) {
			bindings.append(self.expect_name(diags).text)
			if not self.eat(TokKind.Comma) { break }
		}

		void self.expect(TokKind.RParen, "')'", diags)
	} else if first.text != "null" and not first.text.is_empty() {
		fb := first.text.view_bytes()[0]

		if fb >= b'a' and fb <= b'z' {
			is_bare = true
			bindings.append(first.text)
		}
	}

	return ArmPat(
		expr: path, range_end: null, bindings: bindings, is_bare: is_bare, span: sp
	)
}

fn var Parser.parse_match_expr(var diags &DiagBag) Expr {
	sp := self.bump().span  // 'match'
	scrut := self.parse_expr(0, diags)
	var arms = List[MatchArm]()
	void self.expect(TokKind.LBrace, "'{'", diags)
	self.skip_nl()

	while not self.at_end() and not self.at(TokKind.RBrace) {
		arm_sp := self.peek().span.clone()
		var pats = [self.parse_arm_pat(diags)]

		while self.eat(TokKind.Pipe) {
			self.skip_nl()
			pats.append(self.parse_arm_pat(diags))
		}

		void self.expect(TokKind.FatArrow, "'=>'", diags)

		var body = List[Stmt]()
		var value Expr? = null

		if self.at(TokKind.LBrace) {
			body = self.parse_block(diags)
		} else if (
			self.at(TokKind.KwReturn) or self.at(TokKind.KwBreak)
			or self.at(TokKind.KwContinue) or self.at(TokKind.KwVoid)
		) {
			body.append(self.parse_stmt(diags))
		} else {
			value = self.parse_expr(0, diags)
		}

		arms.append(MatchArm(pats: pats, body: body, value: value, span: arm_sp))
		self.skip_nl()
	}

	void self.expect(TokKind.RBrace, "'}'", diags)
	return Expr(id: self.alloc_id(), kind: ExprKind.MatchExpr(scrut, arms), span: sp)
}
