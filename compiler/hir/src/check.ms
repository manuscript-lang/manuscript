// Two-pass type checker and AST -> packed SoA HIR lowerer.
// Pass 1 collects function signatures; Pass 2 checks bodies, mutability, and purity.
import (
	FnSummary,
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_BREAK,
	HK_CALL,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_CONTINUE,
	HK_DIV_CHECKED,
	HK_EXPR_STMT,
	HK_FIELD_GET,
	HK_FIELD_SET,
	HK_FOR_RANGE,
	HK_IF,
	HK_INT_LIT,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_OR,
	HK_PRINT,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_LIT,
	HK_SUB_CHECKED,
	HK_WHILE,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL,
	PURITY_PARTIAL,
	PURITY_TOTAL,
	hir_module_new from "./hir.ms",
	TY_BOOL,
	TY_ERROR,
	TY_INT,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_VOID,
	is_struct_ty,
	resolve_primitive_type,
	struct_idx,
	type_display from "./types.ms",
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
	BOP_MUL,
	BOP_NE,
	BOP_OR,
	BOP_RANGE,
	BOP_SUB,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_CONTINUE,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_IDENT,
	NK_IF,
	NK_INT_LIT,
	NK_LET,
	NK_MEMBER,
	NK_RETURN,
	NK_STR_LIT,
	NK_TYPE_DECL,
	NK_UNARY,
	NK_VAR,
	NK_WHILE,
	UOP_NEG from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

type Checker {
	hir HirModule
	fn_index Map[String, UInt32]
	struct_index Map[String, UInt32]
	consts Map[String, Int]
	locals Map[String, UInt32]
	local_names List[String]
	local_types List[UInt32]
	local_mut List[Bool]
	current_ret UInt32
	current_purity UInt8
	loop_depth Int
}

fn Checker.resolve_type(name String) UInt32 {
	p := resolve_primitive_type(name)
	if p != TY_ERROR { return p }

	s := self.struct_index.get(name)
	if s != null { return TY_STRUCT_BASE + s }

	return TY_ERROR
}

fn Checker.find_field(sty UInt32, field_name String) Int {
	if not is_struct_ty(sty) { return -1 }

	st := self.hir.structs[struct_idx(sty)]
	for i in 0..st.field_names.length() {
		if st.field_names[i] == field_name { return i }
	}
	return -1
}

fn var Checker.report(move span Span, message String) Void {
	self.hir.diags.append(Diagnostic("type", span, message.clone()))
}

fn var Checker.bump_purity(p UInt8) Void {
	if p > self.current_purity { self.current_purity = p }
}

fn var Checker.declare_local(name String, ty UInt32, mutable Bool) UInt32 {
	id := self.local_names.length().to_uint32() or 0
	self.local_names.append(name.clone())
	self.local_types.append(ty)
	self.local_mut.append(mutable)
	self.locals[name.clone()] = id
	return id
}

fn var Checker.check_block(ast Ast, node UInt32) UInt32 {
	if node == AST_NONE { return HIR_NONE }

	ex := ast.lhs(node).to_int()
	count := ast.rhs(node).to_int()
	var stmts = List[UInt32]()

	for i in 0..count {
		s := self.check_stmt(ast, ast.extra[ex + i])
		if s != HIR_NONE {
			stmts.append(s)
		}
	}

	hir_ex := self.hir.extra.length().to_uint32() or 0
	for s in stmts {
		_p := self.hir.push_extra(s)
	}
	return self.hir.add_node(
		HK_BLOCK,
		TY_VOID,
		hir_ex,
		stmts.length().to_uint32() or 0,
		ast.span(node).clone(),
	)
}

fn var Checker.check_stmt(ast Ast, node UInt32) UInt32 {
	tag := ast.tag(node)
	span := ast.span(node).clone()

	if tag == NK_RETURN {
		expr_node := ast.lhs(node)

		if expr_node == AST_NONE {
			if self.current_ret != TY_VOID and self.current_ret != TY_ERROR {
				self.report(
					span.clone(),
					f"expected return value of type {type_display(self.current_ret)}",
				)
			}
			return self.hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span)
		}

		expr := self.check_expr(ast, expr_node)
		ety := self.hir.ty(expr)
		if ety != TY_ERROR and self.current_ret != TY_ERROR and ety != self.current_ret {
			self.report(
				span.clone(),
				f"expected {type_display(self.current_ret)}, found {type_display(ety)} in return",
			)
		}
		return self.hir.add_node(HK_RETURN, TY_VOID, expr, 0, span)
	}

	if tag == NK_LET or tag == NK_VAR {
		name := ast.strings.get(ast.lhs(node)).clone()
		init := self.check_expr(ast, ast.rhs(node))
		ity := self.hir.ty(init)
		id := self.declare_local(name, ity, tag == NK_VAR)
		return self.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, init, span)
	}

	if tag == NK_ASSIGN {
		name := ast.strings.get(ast.lhs(node)).clone()
		rhs := self.check_expr(ast, ast.rhs(node))
		found := self.locals.get(name)

		if found == null {
			self.report(span.clone(), f"unknown binding `{name}`")
			return HIR_NONE
		}

		id := found
		if not self.local_mut[id.to_int()] {
			self.report(
				span.clone(),
				f"cannot assign to immutable binding `{name}`; declare it with `var`",
			)
		}

		lty := self.local_types[id.to_int()]
		rty := self.hir.ty(rhs)
		if lty != TY_ERROR and rty != TY_ERROR and lty != rty {
			self.report(
				span.clone(),
				f"cannot assign {type_display(rty)} to `{name}` of type {type_display(lty)}",
			)
		}
		return self.hir.add_node(HK_LOCAL_SET, TY_VOID, id, rhs, span)
	}

	if tag == NK_ASSIGN_TARGET {
		target := ast.lhs(node)
		rhs := self.check_expr(ast, ast.rhs(node))

		if ast.tag(target) == NK_MEMBER and ast.tag(ast.lhs(target)) == NK_IDENT {
			vname := ast.strings.get(ast.lhs(ast.lhs(target))).clone()
			fname := ast.strings.get(ast.rhs(target)).clone()
			lid := self.locals.get(vname)

			if lid != null {
				fidx := self.find_field(self.local_types[lid.to_int()], fname)

				if fidx >= 0 {
					ex := self.hir.push_extra(fidx.to_uint32() or 0)
					_r := self.hir.push_extra(rhs)
					return self.hir.add_node(HK_FIELD_SET, TY_VOID, lid, ex, span)
				}
			}
		}

		return HIR_NONE
	}

	if tag == NK_BREAK {
		if self.loop_depth == 0 {
			self.report(span.clone(), "`break` outside loop")
		}
		return self.hir.add_node(HK_BREAK, TY_VOID, 0, 0, span)
	}

	if tag == NK_CONTINUE {
		if self.loop_depth == 0 {
			self.report(span.clone(), "`continue` outside loop")
		}
		return self.hir.add_node(HK_CONTINUE, TY_VOID, 0, 0, span)
	}

	if tag == NK_WHILE {
		cond := self.check_expr(ast, ast.lhs(node))
		cty := self.hir.ty(cond)
		if cty != TY_ERROR and cty != TY_BOOL {
			self.report(
				span.clone(),
				f"while condition must be Bool, found {type_display(cty)}",
			)
		}
		self.loop_depth += 1

		body := self.check_block(ast, ast.rhs(node))
		self.loop_depth -= 1
		return self.hir.add_node(HK_WHILE, TY_VOID, cond, body, span)
	}

	if tag == NK_FOR {
		ex := ast.rhs(node).to_int()
		iter_ast := ast.extra[ex]
		body_ast := ast.extra[ex + 1]

		if ast.tag(iter_ast) == NK_BINARY and ast.lhs(iter_ast) == BOP_RANGE {
			rex := ast.rhs(iter_ast).to_int()
			start_h := self.check_expr(ast, ast.extra[rex])
			end_h := self.check_expr(ast, ast.extra[rex + 1])
			vname := if ast.lhs(node) != 0 {
				ast.strings.get(ast.lhs(node)).clone()
			} else {
				"_"
			}
			vid := self.declare_local(vname, TY_INT, false)
			self.loop_depth += 1

			body_h := self.check_block(ast, body_ast)
			self.loop_depth -= 1

			fex := self.hir.push_extra(start_h)
			_e1 := self.hir.push_extra(end_h)
			_e2 := self.hir.push_extra(body_h)
			return self.hir.add_node(HK_FOR_RANGE, TY_VOID, vid, fex, span)
		}

		return HIR_NONE
	}

	if tag == NK_EXPR_STMT {
		expr := self.check_expr(ast, ast.lhs(node))
		return self.hir.add_node(HK_EXPR_STMT, TY_VOID, expr, 0, span)
	}

	return HIR_NONE
}

fn var Checker.check_expr(ast Ast, node UInt32) UInt32 {
	if node == AST_NONE { return HIR_NONE }

	tag := ast.tag(node)
	span := ast.span(node).clone()

	if tag == NK_INT_LIT {
		val := ast.ints[ast.lhs(node).to_int()]
		id := self.hir.add_int(val)
		return self.hir.add_node(HK_INT_LIT, TY_INT, id, 0, span)
	}

	if tag == NK_BOOL_LIT {
		return self.hir.add_node(HK_BOOL_LIT, TY_BOOL, ast.lhs(node), 0, span)
	}

	if tag == NK_STR_LIT {
		text := ast.strings.get(ast.lhs(node)).clone()
		sid := self.hir.strings.intern(text)
		return self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	if tag == NK_IDENT {
		name := ast.strings.get(ast.lhs(node)).clone()
		found := self.locals.get(name)

		if found == null {
			cval := self.consts.get(name)

			if cval != null {
				id := self.hir.add_int(cval)
				return self.hir.add_node(HK_INT_LIT, TY_INT, id, 0, span)
			}

			self.report(span.clone(), f"unknown binding `{name}`")
			return self.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		ty := self.local_types[found.to_int()]
		return self.hir.add_node(HK_LOCAL_GET, ty, found, 0, span)
	}

	if tag == NK_UNARY {
		op := ast.lhs(node)
		operand := self.check_expr(ast, ast.rhs(node))
		oty := self.hir.ty(operand)

		if op == UOP_NEG {
			if oty != TY_ERROR and oty != TY_INT {
				self.report(
					span.clone(),
					f"unary `-` requires Int, found {type_display(oty)}",
				)
			}
			self.bump_purity(PURITY_PARTIAL)
			return self.hir.add_node(HK_NEG_CHECKED, TY_INT, operand, 0, span)
		}

		if oty != TY_ERROR and oty != TY_BOOL {
			self.report(span.clone(), f"`not` requires Bool, found {type_display(oty)}")
		}
		return self.hir.add_node(HK_NOT, TY_BOOL, operand, 0, span)
	}

	if tag == NK_BINARY {
		return self.check_binary(ast, node, span)
	}
	if tag == NK_CALL {
		return self.check_call(ast, node, span)
	}

	if tag == NK_MEMBER {
		target := self.check_expr(ast, ast.lhs(node))
		fname := ast.strings.get(ast.rhs(node)).clone()
		fidx := self.find_field(self.hir.ty(target), fname)

		if fidx < 0 {
			self.report(span.clone(), f"unknown field `{fname}`")
			return self.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
		}

		fty := self.hir.structs[struct_idx(self.hir.ty(target))].field_types[fidx]
		return self.hir.add_node(HK_FIELD_GET, fty, target, fidx.to_uint32() or 0, span)
	}

	if tag == NK_CALL_EXPR {
		callee := ast.lhs(node)

		if ast.tag(callee) == NK_MEMBER {
			recv := self.check_expr(ast, ast.lhs(callee))
			mname := ast.strings.get(ast.rhs(callee)).clone()
			rty := self.hir.ty(recv)

			if is_struct_ty(rty) {
				sname := self.hir.structs[struct_idx(rty)].name
				mangled := f"{sname}__{mname}"
				fid := self.fn_index.get(mangled)

				if fid != null {
					ex := ast.rhs(node).to_int()
					argc := ast.extra[ex].to_int()
					var args = [recv]
					var ai = 0

					while ai < argc {
						args.append(self.check_expr(ast, ast.extra[ex + 1 + ai]))
						ai += 1
					}

					hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
					for a in args {
						_p := self.hir.push_extra(a)
					}
					return self.hir.add_node(
						HK_CALL,
						self.hir.funcs[fid.to_int()].ret_type,
						fid,
						hir_ex,
						span,
					)
				}
			}

			self.report(span.clone(), f"unknown method `{mname}`")
		}

		return HIR_NONE
	}

	if tag == NK_IF {
		cond := self.check_expr(ast, ast.lhs(node))
		cty := self.hir.ty(cond)
		if cty != TY_ERROR and cty != TY_BOOL {
			self.report(
				span.clone(),
				f"if condition must be Bool, found {type_display(cty)}",
			)
		}

		ex := ast.rhs(node).to_int()
		then_ast := ast.extra[ex]
		else_ast := ast.extra[ex + 1]
		then_hir := self.check_block(ast, then_ast)
		var else_hir = HIR_NONE

		if else_ast != AST_NONE {
			if ast.tag(else_ast) == NK_IF {
				else_hir = self.check_expr(ast, else_ast)
			} else {
				else_hir = self.check_block(ast, else_ast)
			}
		}

		hir_ex := self.hir.push_extra(then_hir)
		_e := self.hir.push_extra(else_hir)
		res_ty := infer_if_ty(self.hir, then_hir, else_hir)
		return self.hir.add_node(HK_IF, res_ty, cond, hir_ex, span)
	}

	return HIR_NONE
}

fn infer_if_ty(hir HirModule, then_h, else_h UInt32) UInt32 {
	if else_h == HIR_NONE { return TY_VOID }

	tty := branch_value_ty(hir, then_h)
	ety := branch_value_ty(hir, else_h)
	if tty != TY_VOID and tty == ety { return tty }

	return TY_VOID
}

fn branch_value_ty(hir HirModule, node UInt32) UInt32 {
	if node == HIR_NONE { return TY_VOID }
	if hir.tag(node) == HK_IF {
		return hir.ty(node)
	}
	if hir.tag(node) != HK_BLOCK { return hir.ty(node) }

	cnt := hir.rhs(node).to_int()
	if cnt == 0 { return TY_VOID }

	last := hir.extra[hir.lhs(node).to_int() + cnt - 1]
	if hir.tag(last) == HK_EXPR_STMT { return hir.ty(hir.lhs(last)) }

	return TY_VOID
}

fn var Checker.check_binary(ast Ast, node UInt32, move span Span) UInt32 {
	op := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	lhs := self.check_expr(ast, ast.extra[ex])
	rhs := self.check_expr(ast, ast.extra[ex + 1])
	lty := self.hir.ty(lhs)
	rty := self.hir.ty(rhs)

	if op == BOP_AND or op == BOP_OR {
		if lty != TY_ERROR and lty != TY_BOOL {
			self.report(
				span.clone(),
				f"logical operator requires Bool, found {type_display(lty)}",
			)
		}
		if rty != TY_ERROR and rty != TY_BOOL {
			self.report(
				span.clone(),
				f"logical operator requires Bool, found {type_display(rty)}",
			)
		}

		hk := if op == BOP_AND { HK_AND } else { HK_OR }
		return self.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	if op == BOP_EQ or op == BOP_NE {
		if lty != TY_ERROR and rty != TY_ERROR and lty != rty {
			self.report(
				span.clone(),
				f"cannot compare {type_display(lty)} and {type_display(rty)}",
			)
		}

		hk := if op == BOP_EQ { HK_CMP_EQ } else { HK_CMP_NE }
		return self.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	if op == BOP_LT or op == BOP_LE or op == BOP_GT or op == BOP_GE {
		if lty != TY_ERROR and lty != TY_INT {
			self.report(
				span.clone(),
				f"ordering comparison requires Int, found {type_display(lty)}",
			)
		}
		if rty != TY_ERROR and rty != TY_INT {
			self.report(
				span.clone(),
				f"ordering comparison requires Int, found {type_display(rty)}",
			)
		}

		hk := if op == BOP_LT {
			HK_CMP_LT
		} else if op == BOP_LE {
			HK_CMP_LE
		} else if op == BOP_GT {
			HK_CMP_GT
		} else {
			HK_CMP_GE
		}
		return self.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	// Arithmetic ops: explicit checked operations in HIR.
	if lty != TY_ERROR and lty != TY_INT {
		self.report(span.clone(), f"arithmetic requires Int, found {type_display(lty)}")
	}
	if rty != TY_ERROR and rty != TY_INT {
		self.report(span.clone(), f"arithmetic requires Int, found {type_display(rty)}")
	}
	self.bump_purity(PURITY_PARTIAL)

	hk := if op == BOP_ADD {
		HK_ADD_CHECKED
	} else if op == BOP_SUB {
		HK_SUB_CHECKED
	} else if op == BOP_MUL {
		HK_MUL_CHECKED
	} else if op == BOP_DIV {
		HK_DIV_CHECKED
	} else {
		HK_MOD_CHECKED
	}
	return self.hir.add_node(hk, TY_INT, lhs, rhs, span)
}

fn var Checker.check_call(ast Ast, node UInt32, move span Span) UInt32 {
	name := ast.strings.get(ast.lhs(node)).clone()
	ex := ast.rhs(node).to_int()
	argc := ast.extra[ex].to_int()
	var args = List[UInt32]()
	var arg_i = 0

	while arg_i < argc {
		args.append(self.check_expr(ast, ast.extra[ex + 1 + arg_i]))
		arg_i += 1
	}

	if name == "print" {
		if args.length() != 1 {
			self.report(span.clone(), "print expects 1 argument")
			return self.hir.add_node(HK_PRINT, TY_VOID, HIR_NONE, 0, span)
		}

		self.bump_purity(PURITY_EFFECTFUL)
		return self.hir.add_node(HK_PRINT, TY_VOID, args[0], 0, span)
	}

	s_id := self.struct_index.get(name)

	if s_id != null {
		hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
		for a in args { _p := self.hir.push_extra(a) }
		return self.hir.add_node(
			HK_STRUCT_INIT,
			TY_STRUCT_BASE + s_id,
			s_id,
			hir_ex,
			span,
		)
	}

	found := self.fn_index.get(name)

	if found == null {
		self.report(span.clone(), f"unknown function `{name}`")
		return self.hir.add_node(HK_CALL, TY_ERROR, 0, 0, span)
	}

	fn_id := found
	callee_ret := self.hir.funcs[fn_id.to_int()].ret_type
	expected_argc := self.hir.funcs[fn_id.to_int()].param_types.length()

	if argc != expected_argc {
		self.report(
			span.clone(),
			f"`{name}` expects {expected_argc} arguments, got {argc}",
		)
	} else {
		for i in 0..argc {
			aty := self.hir.ty(args[i])
			pty := self.hir.funcs[fn_id.to_int()].param_types[i]
			if aty != TY_ERROR and pty != TY_ERROR and aty != pty {
				self.report(
					span.clone(),
					f"argument {i + 1} to `{name}`: expected {type_display(pty)}, found {type_display(aty)}",
				)
			}
		}
	}

	hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
	for a in args {
		_p := self.hir.push_extra(a)
	}
	return self.hir.add_node(HK_CALL, callee_ret, fn_id, hir_ex, span)
}

fn eval_const_int(ast Ast, node UInt32) Int? {
	if node == AST_NONE { return null }
	if ast.tag(node) == NK_INT_LIT { return ast.ints[ast.lhs(node).to_int()] }

	if ast.tag(node) == NK_UNARY and ast.lhs(node) == UOP_NEG {
		inner := eval_const_int(ast, ast.rhs(node))
		if inner != null { return -inner }
	}

	return null
}

export fn check_ast(ast Ast) HirModule {
	var cx = Checker(
		hir_module_new(),
		Map[String, UInt32](),
		Map[String, UInt32](),
		Map[String, Int](),
		Map[String, UInt32](),
		[],
		[],
		[],
		TY_VOID,
		PURITY_TOTAL,
		0,
	)
	cx.hir.diags.append_all(ast.diags.clone())

	// Pass 0: register constants and nominal struct declarations.
	for decl in ast.decls {
		if ast.tag(decl) == NK_CONST_DECL {
			cname := ast.strings.get(ast.lhs(decl)).clone()
			val := eval_const_int(ast, ast.extra[ast.rhs(decl).to_int() + 2])
			if val != null { cx.consts[cname] = val }
			continue
		}

		if ast.tag(decl) != NK_TYPE_DECL { continue }

		sname := ast.strings.get(ast.lhs(decl)).clone()
		sid := cx.hir.structs.length().to_uint32() or 0
		cx.struct_index[sname.clone()] = sid
		cx.hir.structs.append(HirStruct(sid, sname, [], []))
	}

	for decl in ast.decls {
		if ast.tag(decl) != NK_TYPE_DECL { continue }

		sname := ast.strings.get(ast.lhs(decl)).clone()
		sid := cx.struct_index.get(sname) or 0
		ex := ast.rhs(decl).to_int()
		fc := ast.extra[ex + 1].to_int()
		var fnames = List[String]()
		var ftypes = List[UInt32]()
		var fi = 0

		while fi < fc {
			fn_name := ast.strings.get(ast.extra[ex + 2 + fi * 3]).clone()
			ft_node := ast.extra[ex + 2 + fi * 3 + 1]
			ft_name := if ft_node != AST_NONE {
				ast.strings.get(ast.lhs(ft_node)).clone()
			} else {
				"Int"
			}
			fnames.append(fn_name)
			ftypes.append(cx.resolve_type(ft_name))
			fi += 1
		}

		cx.hir.structs[sid.to_int()].field_names = fnames
		cx.hir.structs[sid.to_int()].field_types = ftypes
	}

	// Pass 1: declare all function and method signatures.
	var body_nodes = List[UInt32]()

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		raw_name := ast.strings.get(ast.lhs(decl)).clone()
		ex := ast.rhs(decl).to_int()
		ret_name := ast.strings.get(ast.extra[ex]).clone()
		flags := ast.extra[ex + 1]
		is_ext := flags >= 2
		pcount := ast.extra[ex + 2].to_int()
		body_node := ast.extra[ex + 3 + pcount * 2]
		recv_idx := ex + 3 + pcount * 2 + 1
		recv_id := if recv_idx < ast.extra.length() { ast.extra[recv_idx] } else { 0 }
		var pnames = List[String]()
		var ptypes = List[UInt32]()
		var name = raw_name

		if recv_id != 0 {
			rname := ast.strings.get(recv_id).clone()
			name = f"{rname}__{name}"
			pnames.append("self")
			ptypes.append(cx.resolve_type(rname))
		}

		for i in 0..pcount {
			pn := ast.strings.get(ast.extra[ex + 3 + i * 2]).clone()
			pt_name := ast.strings.get(ast.extra[ex + 4 + i * 2]).clone()
			pt := cx.resolve_type(pt_name)
			if pt == TY_ERROR {
				cx.report(ast.span(decl).clone(), f"unknown type `{pt_name}`")
			}
			pnames.append(pn)
			ptypes.append(pt)
		}

		ret_ty := cx.resolve_type(ret_name)
		if ret_ty == TY_ERROR {
			cx.report(ast.span(decl).clone(), f"unknown return type `{ret_name}`")
		}
		body_nodes.append(body_node)

		id := cx.hir.funcs.length().to_uint32() or 0
		cx.fn_index[name.clone()] = id
		cx.hir.funcs.append(
			HirFunc(
				id: id,
				name: name,
				exported: (flags % 2) == 1,
				is_extern: is_ext,
				purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
				param_names: pnames,
				param_types: ptypes,
				ret_type: ret_ty,
				local_names: [],
				local_types: [],
				local_mut: [],
				body: HIR_NONE,
				span: ast.span(decl).clone(),
			)
		)
	}

	// Pass 2: type-check each function body and populate ModuleSummary.
	for i in 0..cx.hir.funcs.length() {
		cx.locals.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.current_ret = cx.hir.funcs[i].ret_type
		cx.current_purity = if cx.hir.funcs[i].is_extern {
			PURITY_EFFECTFUL
		} else {
			PURITY_TOTAL
		}
		cx.loop_depth = 0

		pcount := cx.hir.funcs[i].param_names.length()

		for p in 0..pcount {
			pname := cx.hir.funcs[i].param_names[p].clone()
			ptype := cx.hir.funcs[i].param_types[p]
			_id := cx.declare_local(pname, ptype, false)
		}

		if not cx.hir.funcs[i].is_extern {
			body_hir := cx.check_block(ast, body_nodes[i])
			cx.hir.funcs[i].body = body_hir
		}

		cx.hir.funcs[i].purity = cx.current_purity
		cx.hir.funcs[i].local_names = cx.local_names.clone()
		cx.hir.funcs[i].local_types = cx.local_types.clone()
		cx.hir.funcs[i].local_mut = cx.local_mut.clone()
		if cx.hir.funcs[i].exported {
			cx.hir.summary.exports.append(
				FnSummary(
					cx.hir.funcs[i].name.clone(),
					cx.hir.funcs[i].param_types.clone(),
					cx.hir.funcs[i].ret_type,
					cx.hir.funcs[i].purity,
				)
			)
		}
	}

	return cx.hir
}

fn load_import_structs(
	graph ProjectGraph,
	mi Int,
	mod_structs List[Map[String, UInt32]],
) Map[String, UInt32] {
	var out = mod_structs[mi].clone()
	mod := graph.modules[mi]

	for imp in mod.ast.imports() {
		dep := mod.spec_to_dep.get(imp.path)
		if dep == null { continue }

		sid := mod_structs[dep.to_int()].get(imp.orig)
		if sid != null { out[imp.alias.clone()] = sid }
	}

	return out
}

fn register_project_structs(
	var cx Checker,
	graph ProjectGraph,
	var mod_structs List[Map[String, UInt32]],
	var mod_consts List[Map[String, Int]],
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		ast := graph.modules[mi].ast
		cx.hir.diags.append_all(ast.diags.clone())

		for decl in ast.decls {
			tag := ast.tag(decl)

			if tag == NK_CONST_DECL {
				cname := ast.strings.get(ast.lhs(decl)).clone()
				val := eval_const_int(ast, ast.extra[ast.rhs(decl).to_int() + 2])
				if val != null { mod_consts[mi][cname] = val }
			} else if tag == NK_TYPE_DECL {
				sname := ast.strings.get(ast.lhs(decl)).clone()
				mangled := f"m{mi}__{sname}"
				sid := cx.hir.structs.length().to_uint32() or 0
				mod_structs[mi][sname] = sid
				cx.hir.structs.append(HirStruct(sid, mangled, [], []))
			}
		}
	}

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.struct_index = load_import_structs(graph, mi, mod_structs)

		for decl in mod.ast.decls {
			if mod.ast.tag(
				decl
			) != NK_TYPE_DECL { continue }

			sname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			sid := mod_structs[mi].get(sname) or 0
			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()
			var fnames = List[String]()
			var ftypes = List[UInt32]()
			var fi = 0

			while fi < fc {
				fnames.append(
					mod.ast.strings.get(
						mod.ast.extra[ex + 2 + fi * 3]
					).clone()
				)

				ft_node := mod.ast.extra[ex + 2 + fi * 3 + 1]
				ft_name := if ft_node != AST_NONE {
					mod.ast.strings.get(mod.ast.lhs(ft_node)).clone()
				} else {
					"Int"
				}
				ftypes.append(cx.resolve_type(ft_name))
				fi += 1
			}

			cx.hir.structs[sid.to_int()].field_names = fnames
			cx.hir.structs[sid.to_int()].field_types = ftypes
		}
	}
}

fn mangle_project_fn(
	cx Checker,
	mi Int,
	raw_name String,
	is_ext Bool,
	recv_name String,
) String {
	if not recv_name.is_empty() {
		rty := cx.resolve_type(recv_name)
		sname := if is_struct_ty(rty) {
			cx.hir.structs[struct_idx(rty)].name.clone()
		} else {
			recv_name.clone()
		}
		return f"{sname}__{raw_name}"
	}

	if raw_name == "main" or is_ext { return raw_name.clone() }

	return f"m{mi}__{raw_name}"
}

fn register_project_funcs(
	var cx Checker,
	graph ProjectGraph,
	mod_structs List[Map[String, UInt32]],
	var mod_fns List[Map[String, UInt32]],
	var method_fns Map[String, UInt32],
	var body_nodes List[UInt32],
	var body_mod_ids List[Int],
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.struct_index = load_import_structs(graph, mi, mod_structs)

		for decl in mod.ast.decls {
			if mod.ast.tag(
				decl
			) != NK_FN_DECL { continue }

			raw_name := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			ex := mod.ast.rhs(decl).to_int()
			ret_name := mod.ast.strings.get(mod.ast.extra[ex]).clone()
			flags := mod.ast.extra[ex + 1]
			is_ext := flags >= 2
			pcount := mod.ast.extra[ex + 2].to_int()
			body_node := mod.ast.extra[ex + 3 + pcount * 2]
			recv_idx := ex + 3 + pcount * 2 + 1
			recv_id := if recv_idx < mod.ast.extra.length() {
				mod.ast.extra[recv_idx]
			} else {
				0
			}
			recv_name := if recv_id != 0 {
				mod.ast.strings.get(recv_id).clone()
			} else {
				""
			}
			var pnames = List[String]()
			var ptypes = List[UInt32]()

			if recv_id != 0 {
				pnames.append("self")
				ptypes.append(cx.resolve_type(recv_name))
			}

			for i in 0..pcount {
				pn := mod.ast.strings.get(mod.ast.extra[ex + 3 + i * 2]).clone()
				pt_name := mod.ast.strings.get(mod.ast.extra[ex + 4 + i * 2]).clone()
				pnames.append(pn)
				ptypes.append(cx.resolve_type(pt_name))
			}

			mangled := mangle_project_fn(cx, mi, raw_name, is_ext, recv_name)
			ret_ty := cx.resolve_type(ret_name)
			id := cx.hir.funcs.length().to_uint32() or 0

			if recv_id != 0 {
				method_fns[mangled.clone()] = id
			} else {
				mod_fns[mi][raw_name] = id
			}

			body_nodes.append(body_node)
			body_mod_ids.append(mi)
			cx.hir.funcs.append(
				HirFunc(
					id: id,
					name: mangled,
					exported: (flags % 2) == 1,
					is_extern: is_ext,
					purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
					param_names: pnames,
					param_types: ptypes,
					ret_type: ret_ty,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
				)
			)
		}
	}
}

// Multi-module HIR builder: merges all modules in `graph.topo_order` into one
// unified HirModule with mangled cross-module symbols and resolved imports.
export fn check_project_hir(graph ProjectGraph) HirModule {
	var cx = Checker(
		hir_module_new(),
		Map[String, UInt32](),
		Map[String, UInt32](),
		Map[String, Int](),
		Map[String, UInt32](),
		[],
		[],
		[],
		TY_VOID,
		PURITY_TOTAL,
		0,
	)
	var mod_structs = graph.modules.map(m => Map[String, UInt32]())
	var mod_fns = graph.modules.map(m => Map[String, UInt32]())
	var mod_consts = graph.modules.map(m => Map[String, Int]())
	var method_fns = Map[String, UInt32]()
	var body_nodes = List[UInt32]()
	var body_mod_ids = List[Int]()
	register_project_structs(cx, graph, mod_structs, mod_consts)
	register_project_funcs(
		cx,
		graph,
		mod_structs,
		mod_fns,
		method_fns,
		body_nodes,
		body_mod_ids,
	)

	for i in 0..cx.hir.funcs.length() {
		mi := body_mod_ids[i]
		mod := graph.modules[mi]
		cx.fn_index = method_fns.clone()
		for e in mod_fns[mi].entries() { cx.fn_index[e.key.clone()] = e.value }
		cx.struct_index = mod_structs[mi].clone()
		cx.consts = mod_consts[mi].clone()

		for imp in mod.ast.imports() {
			dep := mod.spec_to_dep.get(imp.path)
			if dep == null { continue }

			di := dep.to_int()
			fid := mod_fns[di].get(imp.orig)
			if fid != null { cx.fn_index[imp.alias.clone()] = fid }

			sid := mod_structs[di].get(imp.orig)
			if sid != null { cx.struct_index[imp.alias.clone()] = sid }

			cv := mod_consts[di].get(imp.orig)
			if cv != null { cx.consts[imp.alias.clone()] = cv }
		}

		cx.locals.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.current_ret = cx.hir.funcs[i].ret_type
		cx.current_purity = if cx.hir.funcs[i].is_extern {
			PURITY_EFFECTFUL
		} else {
			PURITY_TOTAL
		}
		cx.loop_depth = 0
		for p in 0..cx.hir.funcs[i].param_names.length() {
			_id := cx.declare_local(
				cx.hir.funcs[i].param_names[p].clone(),
				cx.hir.funcs[i].param_types[p],
				false,
			)
		}
		if not cx.hir.funcs[i].is_extern {
			cx.hir.funcs[i].body = cx.check_block(mod.ast, body_nodes[i])
		}
		cx.hir.funcs[i].purity = cx.current_purity
		cx.hir.funcs[i].local_names = cx.local_names.clone()
		cx.hir.funcs[i].local_types = cx.local_types.clone()
		cx.hir.funcs[i].local_mut = cx.local_mut.clone()
	}

	return cx.hir
}
