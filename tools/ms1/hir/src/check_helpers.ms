// Pure AST/HIR helper functions shared by single-file and multi-module type checking.
import (
	BytesBuilder from "@std/bytes.ms",

	HIR_NONE,
	HK_BLOCK,
	HK_BREAK,
	HK_CONTINUE,
	HK_EXPR_STMT,
	HK_IF,
	HK_LIST_NEW,
	HK_MATCH,
	HK_RES_ERR,
	HK_RES_OK,
	HK_RETURN,
	HirEnum,
	HirModule from "./hir.ms",
	TY_ANY,
	TY_INT,
	TY_NEVER,
	TY_NULL,
	TY_VOID,
	is_int_type,
	is_list_ty,
	is_nullable_ty,
	is_result_ty,
	make_nullable_ty,
	nullable_inner from "./types.ms",
	AST_NONE,
	Ast,
	BOP_AND,
	BOP_EQ,
	BOP_NE,
	BOP_OR,
	NK_BINARY,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CONTINUE,
	NK_FLOAT_LIT,
	NK_IDENT,
	NK_INT_LIT,
	NK_LIST_LIT,
	NK_MEMBER,
	NK_NULL_LIT,
	NK_RETURN,
	NK_STR_LIT,
	NK_TYPE_REF from "@syntax/ast.ms",
)

export fn null_check_var(ast &Ast, cond UInt32, want_ne Bool) String {
	if cond == AST_NONE or ast.tag(cond) != NK_BINARY { return "" }

	op := ast.lhs(cond)
	if want_ne and op != BOP_NE { return "" }
	if not want_ne and op != BOP_EQ { return "" }

	ex := ast.rhs(cond).to_int()
	lhs := ast.extra[ex]
	rhs := ast.extra[ex + 1]
	if ast.tag(lhs) == NK_IDENT and ast.tag(rhs) == NK_NULL_LIT {
		return ast.strings.get(ast.lhs(lhs)).clone()
	}
	if ast.tag(rhs) == NK_IDENT and ast.tag(lhs) == NK_NULL_LIT {
		return ast.strings.get(ast.lhs(rhs)).clone()
	}

	return ""
}

// Every local that `cond` proves non-null when it is false: each `x == null` of an
// `or` chain.
export fn collect_null_vars(ast &Ast, cond UInt32, var out &List[String]) Void {
	if cond == AST_NONE or ast.tag(cond) != NK_BINARY { return }

	if ast.lhs(cond) == BOP_OR {
		ex := ast.rhs(cond).to_int()
		collect_null_vars(ast, ast.extra[ex], out)
		collect_null_vars(ast, ast.extra[ex + 1], out)
		return
	}

	nv := null_check_var(ast, cond, false)
	if not nv.is_empty() { out.append(nv) }
}

export fn collect_non_null_vars(ast &Ast, cond UInt32, var out &List[String]) Void {
	if cond == AST_NONE or ast.tag(cond) != NK_BINARY { return }

	op := ast.lhs(cond)

	if op == BOP_AND {
		ex := ast.rhs(cond).to_int()
		collect_non_null_vars(ast, ast.extra[ex], out)
		collect_non_null_vars(ast, ast.extra[ex + 1], out)
		return
	}

	nv := null_check_var(ast, cond, true)
	if not nv.is_empty() { out.append(nv) }
}

export fn is_simple_default(ast &Ast, node UInt32) Bool {
	if node == AST_NONE { return false }

	t := ast.tag(node)
	return (
		t == NK_BOOL_LIT or t == NK_INT_LIT or t == NK_FLOAT_LIT or t == NK_STR_LIT
		or t == NK_NULL_LIT or t == NK_LIST_LIT or t == NK_MEMBER
	)
}

export fn block_always_exits(ast &Ast, blk UInt32) Bool {
	if blk == AST_NONE { return false }

	ex := ast.lhs(blk).to_int()
	cnt := ast.rhs(blk).to_int()
	if cnt == 0 { return false }

	last := ast.tag(ast.extra[ex + cnt - 1])
	return last == NK_RETURN or last == NK_BREAK or last == NK_CONTINUE
}

export fn infer_if_ty(hir &HirModule, then_h, else_h UInt32) UInt32 {
	if else_h == HIR_NONE { return TY_VOID }

	tty := branch_value_ty(hir, then_h)
	ety := branch_value_ty(hir, else_h)
	if tty != TY_VOID and tty == ety { return tty }
	if tty == TY_NEVER and ety != TY_VOID { return ety }
	if ety == TY_NEVER and tty != TY_VOID { return tty }
	if tty == TY_NULL and ety != TY_VOID { return make_nullable_ty(ety) }
	if ety == TY_NULL and tty != TY_VOID { return make_nullable_ty(tty) }
	if is_int_type(tty) and ety == TY_INT { return tty }
	if tty == TY_INT and is_int_type(ety) { return ety }
	if is_nullable_ty(tty) and nullable_inner(tty) == ety { return tty }
	if is_nullable_ty(ety) and nullable_inner(ety) == tty { return ety }

	return TY_VOID
}

// The node that gives a branch its value: the branch itself, or the last expression of
// its block.
export fn branch_value_node(hir &HirModule, node UInt32) UInt32 {
	if node == HIR_NONE or hir.tag(node) != HK_BLOCK { return node }

	cnt := hir.rhs(node).to_int()
	if cnt == 0 { return HIR_NONE }

	last := hir.extra[hir.lhs(node).to_int() + cnt - 1]
	if hir.tag(last) == HK_EXPR_STMT { return hir.lhs(last) }

	return HIR_NONE
}

// Whether the literal `node` of type `ty` has no type of its own and can take `other`.
export fn takes_type_of(hir &HirModule, node, ty, other UInt32) Bool {
	if node == HIR_NONE { return false }
	if hir.tag(node) == HK_LIST_NEW { return ty == TY_ANY and is_list_ty(other) }

	return (
		(hir.tag(node) == HK_RES_ERR or hir.tag(node) == HK_RES_OK) and is_result_ty(ty)
		and is_result_ty(other)
	)
}

export fn branch_value_ty(hir &HirModule, node UInt32) UInt32 {
	if node == HIR_NONE { return TY_VOID }
	if hir.tag(node) == HK_IF {
		return hir.ty(node)
	}
	if hir.tag(node) != HK_BLOCK { return hir.ty(node) }

	cnt := hir.rhs(node).to_int()
	if cnt == 0 { return TY_VOID }

	last := hir.extra[hir.lhs(node).to_int() + cnt - 1]
	ltag := hir.tag(last)
	if ltag == HK_EXPR_STMT {
		return hir.ty(hir.lhs(last))
	}
	if ltag == HK_RETURN or ltag == HK_BREAK or ltag == HK_CONTINUE {
		return TY_NEVER
	}
	if ltag == HK_BLOCK or ltag == HK_IF { return branch_value_ty(hir, last) }
	if ltag == HK_MATCH { return hir.ty(last) }

	return TY_VOID
}

export fn find_enum_case(en &HirEnum, cname &String) Int {
	for i in 0..en.case_names.length().to_int_wrapping() {
		if en.case_names[i] == cname { return i }
	}
	return -1
}

fn encode_utf8_scalar(cp Int) String {
	var bb = BytesBuilder()

	if cp < 128 {
		bb.append(cp.to_uint8() or 0)
	} else if cp < 2048 {
		bb.append((192 + cp / 64).to_uint8() or 0)
		bb.append((128 + cp % 64).to_uint8() or 0)
	} else if cp < 65536 {
		bb.append((224 + cp / 4096).to_uint8() or 0)
		bb.append((128 + (cp / 64) % 64).to_uint8() or 0)
		bb.append((128 + cp % 64).to_uint8() or 0)
	} else {
		bb.append((240 + cp / 262144).to_uint8() or 0)
		bb.append((128 + (cp / 4096) % 64).to_uint8() or 0)
		bb.append((128 + (cp / 64) % 64).to_uint8() or 0)
		bb.append((128 + cp % 64).to_uint8() or 0)
	}

	return bb.build().decode_utf8() or ""
}

fn hex_digit_val(b Int) Int {
	if b >= 48 and b <= 57 { return b - 48 }
	if b >= 65 and b <= 70 { return b - 55 }
	if b >= 97 and b <= 102 { return b - 87 }

	return -1
}

export fn unescape_str(raw &String) String {
	bytes := raw.view_bytes()
	n := bytes.length()
	var parts = List[String]()
	var i = 0
	var run = 0

	while i < n.to_int_wrapping() {
		if (
			bytes.get(i.to_uint64_wrapping()).to_int() == 92
			and i + 1 < n.to_int_wrapping()
		) {
			if i > run {
				parts.append(
					raw.slice(
						run.to_uint64_wrapping(), i.to_uint64_wrapping()
					)
				)
			}

			nx := bytes.get((i + 1).to_uint64_wrapping()).to_int()

			if nx == 110 {
				parts.append("\n")
				i += 2
			} else if nx == 114 {
				parts.append("\r")
				i += 2
			} else if nx == 116 {
				parts.append("\t")
				i += 2
			} else if nx == 92 {
				parts.append("\\")
				i += 2
			} else if nx == 34 {
				parts.append("\"")
				i += 2
			} else if nx == 123 {
				parts.append("{")
				i += 2
			} else if nx == 125 {
				parts.append("}")
				i += 2
			} else if nx == 48 {
				parts.append(encode_utf8_scalar(0))
				i += 2
			} else if (
				nx == 117 and i + 2 < n.to_int_wrapping()
				and bytes.get((i + 2).to_uint64_wrapping()).to_int() == 123
			) {
				var j = i + 3
				var cp = 0
				var ok_hex = false

				while (
					j < n.to_int_wrapping()
					and bytes.get(j.to_uint64_wrapping()).to_int() != 125
				) {
					d := hex_digit_val(bytes.get(j.to_uint64_wrapping()).to_int())

					if d < 0 {
						ok_hex = false
						break
					}

					cp = cp * 16 + d
					ok_hex = true
					j += 1
				}

				if (
					ok_hex and j < n.to_int_wrapping()
					and bytes.get(j.to_uint64_wrapping()).to_int() == 125
				) {
					parts.append(encode_utf8_scalar(cp))
					i = j + 1
				} else {
					parts.append(
						raw.slice(
							i.to_uint64_wrapping(), (i + 2).to_uint64_wrapping()
						)
					)
					i += 2
				}
			} else {
				parts.append(
					raw.slice(
						i.to_uint64_wrapping(), (i + 2).to_uint64_wrapping()
					)
				)
				i += 2
			}

			run = i
			continue
		}

		i += 1
	}

	if run == 0 { return raw.clone() }

	if run < n.to_int_wrapping() {
		parts.append(raw.slice(run.to_uint64_wrapping(), n))
	}
	return parts.join("")
}

export fn find_param_index(names &List[String], start Int, target &String) Int {
	for i in start..names.length().to_int_wrapping() {
		if names[i] == target { return i - start }
	}
	return -1
}

export fn is_extern_flag(flags UInt32) Bool => ((flags / 2) % 2) == 1

export fn is_recv_var_flag(flags UInt32) Bool => ((flags / 4) % 2) == 1

export fn is_recv_move_flag(flags UInt32) Bool => ((flags / 8) % 2) == 1

export fn is_recv_hold_flag(flags UInt32) Bool => ((flags / 16) % 2) == 1

export fn read_fn_ret_node(ast &Ast, ex, pcount Int) UInt32 {
	idx := ex + 5 + pcount * 2
	return if idx < ast.extra.length().to_int_wrapping() { ast.extra[idx] } else { AST_NONE }
}

// Whether a type AST node is written with `&` (possibly wrapped in `T?` or `T!`).
export fn type_node_is_borrow(ast &Ast, start UInt32) Bool {
	var node = start

	// `T?` and `T!` wrap the type they follow: flags 2 and 3 with the inner type next.
	while node != AST_NONE and ast.tag(node) == NK_TYPE_REF {
		flags := ast.extra[ast.rhs(node).to_int()]
		if ast.lhs(node) != 0 or flags < 2 { return flags % 2 == 1 }

		node = ast.extra[ast.rhs(node).to_int() + 1]
	}

	return false
}

// Whether the declared result type is written with `&`: the result looks at an
// argument.
export fn ret_is_borrow(ast &Ast, ex, pcount Int) Bool => type_node_is_borrow(
	ast, read_fn_ret_node(ast, ex, pcount)
)

export fn read_fn_param_type_node(ast &Ast, ex, pcount, i Int) UInt32 {
	idx := ex + 6 + pcount * 2 + i
	return if idx < ast.extra.length().to_int_wrapping() { ast.extra[idx] } else { AST_NONE }
}

export fn read_fn_param_var(ast &Ast, ex, pcount, i Int) Bool {
	idx := ex + 6 + pcount * 3 + i
	return idx < ast.extra.length().to_int_wrapping() and ast.extra[idx] != 0
}

// The modes of an interface method's parameters, the receiver first: a call through the
// interface hands an argument on only where the method declares it `move`.
export fn iface_param_modes(ast &Ast, mdecl UInt32, pcount Int) List[UInt32] {
	mmode := ast.interface_method_mode(mdecl)
	recv_mode UInt32 := if is_recv_move_flag(mmode) {
		1
	} else if is_recv_hold_flag(mmode) {
		2
	} else {
		0
	}
	var modes List[UInt32] = [recv_mode]
	for i in 0..pcount {
		modes.append(ast.fn_param_mode(mdecl, i))
	}
	return modes
}

export fn read_fn_param_default(ast &Ast, ex, pcount, i Int) UInt32 {
	idx := ex + 6 + pcount * 4 + i
	return if idx < ast.extra.length().to_int_wrapping() { ast.extra[idx] } else { AST_NONE }
}
