// Generic type-argument inference and HIR expression coercion.
import (
	parse from "@std/data/json.ms",

	bounded_var_bounds, is_bounded_type_var from "./check_bounds.ms",
	Checker from "./check_state.ms",
	HIR_NONE, HK_BLOCK, HK_CAST, HK_CLOSURE, HK_ENUM_INIT, HK_EXPR_STMT, HK_FIELD_GET,
	HK_FLOAT_LIT, HK_IF, HK_IFACE_BOX, HK_INDIRECT_CALL, HK_INT_LIT, HK_LIST_LIT,
	HK_LIST_NEW, HK_LOCAL_ADDR, HK_LOCAL_GET, HK_MAP_NEW, HK_NEG_CHECKED, HK_NULL,
	HK_NULLABLE_WRAP, HK_RES_ERR, HK_RES_OK, HK_RETURN, HK_STRUCT_INIT, HirFunc,
	HirStruct from "./hir.ms",
	declared_methods from "./intrinsic_members.ms",
	member_names from "./member_hint.ms",
	declared_name, type_show from "./type_show.ms",
	TY_ANY, TY_BOOL, TY_BYTES, TY_BYTES_BUILDER, TY_ERROR, TY_FLOAT32, TY_FLOAT64,
	TY_INT, TY_INT16, TY_INT32, TY_INT8, TY_NEVER, TY_NULL, TY_SET_BASE, TY_STRING,
	TY_STRUCT_BASE, TY_UINT16, TY_UINT32, TY_UINT64, TY_UINT8, TY_VOID, enum_idx,
	fn_ty_idx, is_enum_ty, is_float_type, is_fn_ty, is_int_type, is_list_ty, is_map_ty,
	is_nullable_ty, is_promise_ty, is_result_ty, is_set_ty, is_struct_ty, list_idx,
	make_nullable_ty, map_idx, nullable_inner, resolve_primitive_type, set_idx,
	struct_idx from "./types.ms",
	AST_NONE, Ast, NK_TYPE_FN, NK_TYPE_REF from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

export fn targs_key(targs &List[UInt32]) String => targs.map(
	t => f"{t.to_int()}"
).join("_")

export fn intern_set_ty(var cx &Checker, elem UInt32) UInt32 {
	mty := cx.intern_map_ty(elem, TY_BOOL)
	return TY_SET_BASE + (map_idx(mty).to_uint32() or 0)
}

export fn set_elem(cx &Checker, sty UInt32) UInt32 => cx.hir.map_keys[set_idx(sty)]

// The type arguments of a built-in generic: `List[T]` has one, `Map[K, V]` two.
export fn builtin_type_args(cx &Checker, ty UInt32) List[UInt32] {
	if is_list_ty(ty) { return [cx.hir.list_elems[list_idx(ty)]] }
	if is_set_ty(ty) { return [set_elem(cx, ty)] }
	if is_map_ty(ty) {
		return [cx.hir.map_keys[map_idx(ty)], cx.hir.map_vals[map_idx(ty)]]
	}

	return []
}

// Whether `node` names a primitive type outright (no type parameter, no arguments) that
// is not `actual`.
fn concrete_part_differs(
	var cx &Checker, pt_ast &Ast, node, actual UInt32, tparam_set &Map[String, Bool]
) Bool {
	if node == AST_NONE or pt_ast.tag(node) != NK_TYPE_REF { return false }
	if actual == TY_ERROR or pt_ast.lhs(node) == 0 { return false }

	ex := pt_ast.rhs(node).to_int()
	if (
		ex + 1 >= pt_ast.extra.length().to_int_wrapping() or pt_ast.extra[ex] != 0
		or pt_ast.extra[ex + 1] != 0
	) {
		return false
	}

	tname := pt_ast.strings.get(pt_ast.lhs(node)).clone()
	if tparam_set.contains(tname) { return false }

	resolved := resolve_primitive_type(tname)
	return resolved != TY_ERROR and resolved != actual
}

fn type_node_has_tparam(ast &Ast, node UInt32, tparam_set &Map[String, Bool]) Bool {
	if node == AST_NONE { return false }

	tag := ast.tag(node)

	if tag == NK_TYPE_FN {
		fex := ast.lhs(node).to_int()
		pc := ast.extra[fex].to_int()
		for k in 0..pc {
			if type_node_has_tparam(ast, ast.extra[fex + 1 + k], tparam_set) {
				return true
			}
		}
		return type_node_has_tparam(ast, ast.rhs(node), tparam_set)
	}

	if tag != NK_TYPE_REF { return false }

	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()

	if name_id == 0 and ex + 1 < ast.extra.length().to_int_wrapping() {
		if type_node_has_tparam(ast, ast.extra[ex + 1], tparam_set) { return true }
		if ast.extra[ex] == 3 and ex + 2 < ast.extra.length().to_int_wrapping() {
			return type_node_has_tparam(ast, ast.extra[ex + 2], tparam_set)
		}

		return false
	}

	if name_id == 0 { return false }
	if tparam_set.contains(ast.strings.get(name_id)) { return true }

	if ex + 1 < ast.extra.length().to_int_wrapping() and ast.extra[ex + 1] > 0 {
		tc := ast.extra[ex + 1].to_int()
		for k in 0..tc {
			if type_node_has_tparam(ast, ast.extra[ex + 2 + k], tparam_set) {
				return true
			}
		}
	}

	return false
}

export fn generic_arg_shape_mismatch(
	pt_ast &Ast, pt_node, actual_ty UInt32, tparam_set &Map[String, Bool]
) Bool {
	if pt_node == AST_NONE or actual_ty == TY_ERROR or actual_ty == TY_NEVER {
		return false
	}
	if pt_ast.tag(pt_node) != NK_TYPE_REF { return false }

	name_id := pt_ast.lhs(pt_node)
	ex := pt_ast.rhs(pt_node).to_int()
	if (
		name_id == 0 or ex + 1 >= pt_ast.extra.length().to_int_wrapping()
		or pt_ast.extra[ex + 1] == 0
	) {
		return false
	}
	if not type_node_has_tparam(pt_ast, pt_node, tparam_set) { return false }

	tname := pt_ast.strings.get(name_id)
	if tname == "List" { return not is_list_ty(actual_ty) }
	if tname == "Set" { return not is_set_ty(actual_ty) }
	if tname == "Map" { return not is_map_ty(actual_ty) }
	if tname == "Promise" {
		return not is_promise_ty(actual_ty) and not is_struct_ty(actual_ty)
	}
	if tname == "Result" { return not is_result_ty(actual_ty) }

	return false
}

export fn infer_type_bindings(
	var cx &Checker, pt_ast &Ast, pt_mod Int, pt_node, actual_ty UInt32,
	tparam_set &Map[String, Bool], var inferred &Map[String, UInt32]
) Bool {
	if pt_node == AST_NONE or actual_ty == TY_ERROR { return false }

	if pt_ast.tag(pt_node) == NK_TYPE_FN {
		if not is_fn_ty(actual_ty) { return false }

		fi := fn_ty_idx(actual_ty)
		fparams := cx.hir.fn_sig_params[fi].clone()
		fret := cx.hir.fn_sig_rets[fi]
		fex := pt_ast.lhs(pt_node).to_int()
		pc := pt_ast.extra[fex].to_int()

		// A function that does not have the shape written binds nothing: a part with no
		// type parameter in it must be the argument's own.
		var parts = List[UInt32]()
		var actuals = List[UInt32]()

		for k in 0..pc {
			if k < fparams.length().to_int_wrapping() {
				parts.append(pt_ast.extra[fex + 1 + k])
				actuals.append(fparams[k])
			}
		}

		rt_node := pt_ast.rhs(pt_node)

		if rt_node != AST_NONE {
			parts.append(rt_node)
			actuals.append(fret)
		}

		for k in 0..parts.length().to_int_wrapping() {
			if concrete_part_differs(cx, pt_ast, parts[k], actuals[k], tparam_set) {
				return cx.has_error_ty(actual_ty)
			}
		}

		var conflict = false
		for k in 0..parts.length().to_int_wrapping() {
			if infer_type_bindings(
				cx, pt_ast, pt_mod, parts[k], actuals[k], tparam_set, inferred
			) {
				conflict = true
			}
		}
		return conflict
	}

	if pt_ast.tag(pt_node) != NK_TYPE_REF { return false }

	name_id := pt_ast.lhs(pt_node)
	ex := pt_ast.rhs(pt_node).to_int()

	if name_id == 0 and ex + 1 < pt_ast.extra.length().to_int_wrapping() {
		// `T?` takes a nullable or a plain `T`, which converts to it.
		if pt_ast.extra[ex] == 2 {
			if actual_ty == TY_NULL { return false }
			return infer_type_bindings(
				cx,
				pt_ast,
				pt_mod,
				pt_ast.extra[ex + 1],
				if is_nullable_ty(actual_ty) {
					nullable_inner(actual_ty)
				} else {
					actual_ty
				},
				tparam_set,
				inferred,
			)
		}

		if pt_ast.extra[ex] == 3 and is_result_ty(actual_ty) {
			var conflict = infer_type_bindings(
				cx, pt_ast, pt_mod, pt_ast.extra[ex + 1], cx.result_ok(actual_ty),
				tparam_set, inferred
			)
			if (
				ex + 2 < pt_ast.extra.length().to_int_wrapping()
				and pt_ast.extra[ex + 2] != AST_NONE
			) {
				if infer_type_bindings(
					cx, pt_ast, pt_mod, pt_ast.extra[ex + 2], cx.result_err(actual_ty),
					tparam_set, inferred
				) {
					conflict = true
				}
			}
			return conflict
		}

		return false
	}

	if name_id == 0 { return false }

	tname := pt_ast.strings.get(name_id).clone()

	if tparam_set.contains(tname) {
		if actual_ty == TY_ANY or actual_ty == TY_NEVER { return false }

		existing := inferred.get(tname)

		if existing == null {
			inferred[tname] = actual_ty
			return false
		}

		if actual_ty == TY_NEVER { return false }

		if existing == TY_NEVER {
			inferred[tname] = actual_ty
			return false
		}

		if existing == TY_NULL {
			if actual_ty != TY_NULL {
				inferred[tname] = make_nullable_ty(actual_ty)
			}
			return false
		}

		if actual_ty == TY_NULL {
			inferred[tname] = make_nullable_ty(existing)
			return false
		}

		if existing == actual_ty { return false }

		if is_nullable_ty(actual_ty) and nullable_inner(actual_ty) == existing {
			inferred[tname] = actual_ty
			return false
		}

		if is_nullable_ty(existing) and nullable_inner(existing) == actual_ty {
			return false
		}

		return true
	}

	if (
		tname == "List" and ex + 2 < pt_ast.extra.length().to_int_wrapping()
		and is_list_ty(actual_ty)
	) {
		return infer_type_bindings(
			cx, pt_ast, pt_mod, pt_ast.extra[ex + 2], cx.list_elem(actual_ty),
			tparam_set, inferred
		)
	}
	if (
		tname == "Set" and ex + 2 < pt_ast.extra.length().to_int_wrapping()
		and is_set_ty(actual_ty)
	) {
		return infer_type_bindings(
			cx, pt_ast, pt_mod, pt_ast.extra[ex + 2], set_elem(cx, actual_ty),
			tparam_set, inferred
		)
	}
	if (
		tname == "Promise" and ex + 2 < pt_ast.extra.length().to_int_wrapping()
		and is_promise_ty(actual_ty)
	) {
		return infer_type_bindings(
			cx, pt_ast, pt_mod, pt_ast.extra[ex + 2], cx.promise_inner(actual_ty),
			tparam_set, inferred
		)
	}

	if (
		tname == "Map" and ex + 3 < pt_ast.extra.length().to_int_wrapping()
		and is_map_ty(actual_ty)
	) {
		var conflict = infer_type_bindings(
			cx, pt_ast, pt_mod, pt_ast.extra[ex + 2], cx.map_key(actual_ty), tparam_set,
			inferred
		)
		if infer_type_bindings(
			cx, pt_ast, pt_mod, pt_ast.extra[ex + 3], cx.map_val(actual_ty), tparam_set,
			inferred
		) {
			conflict = true
		}
		return conflict
	}

	if (
		tname == "Result" and ex + 2 < pt_ast.extra.length().to_int_wrapping()
		and is_result_ty(actual_ty)
	) {
		var conflict = infer_type_bindings(
			cx, pt_ast, pt_mod, pt_ast.extra[ex + 2], cx.result_ok(actual_ty),
			tparam_set, inferred
		)
		if (
			pt_ast.extra[ex + 1] >= 2
			and ex + 3 < pt_ast.extra.length().to_int_wrapping()
		) {
			if infer_type_bindings(
				cx, pt_ast, pt_mod, pt_ast.extra[ex + 3], cx.result_err(actual_ty),
				tparam_set, inferred
			) {
				conflict = true
			}
		}
		return conflict
	}

	if (
		is_enum_ty(actual_ty) and ex + 1 < pt_ast.extra.length().to_int_wrapping()
		and pt_ast.extra[ex + 1] > 0
	) {
		en := cx.hir.enums[enum_idx(actual_ty)].clone()
		expected_base := if pt_mod >= 0 and pt_mod < cx.scopes.length().to_int_wrapping() {
			cx.scopes[pt_mod].enums.get(tname)
		} else {
			cx.enum_id(tname)
		}
		var conflict = false

		if expected_base != null and en.generic_base == expected_base {
			for k in 0..pt_ast.extra[ex + 1].to_int() {
				if k >= en.type_args.length().to_int_wrapping() { break }
				if en.type_args[k] == TY_ERROR { continue }

				if infer_type_bindings(
					cx, pt_ast, pt_mod, pt_ast.extra[ex + 2 + k], en.type_args[k],
					tparam_set, inferred
				) {
					conflict = true
				}
			}
		}

		return conflict
	}

	if (
		is_struct_ty(actual_ty) and ex + 1 < pt_ast.extra.length().to_int_wrapping()
		and pt_ast.extra[ex + 1] > 0
	) {
		st := cx.hir.structs[struct_idx(actual_ty)].clone()
		expected_base := if pt_mod >= 0 and pt_mod < cx.scopes.length().to_int_wrapping() {
			cx.scopes[pt_mod].structs.get(tname)
		} else {
			cx.struct_id(tname)
		}
		var conflict = false

		if expected_base != null and st.generic_base == expected_base {
			tc := pt_ast.extra[ex + 1].to_int()

			for k in 0..tc {
				if k >= st.type_args.length().to_int_wrapping() { break }

				at := st.type_args[k]
				if at != TY_ERROR {
					if infer_type_bindings(
						cx, pt_ast, pt_mod, pt_ast.extra[ex + 2 + k], at, tparam_set,
						inferred
					) {
						conflict = true
					}
				}
			}
		}

		return conflict
	}

	return false
}

fn bind_iface_self(ty, contract, receiver UInt32) UInt32 {
	if ty == contract { return receiver }
	return ty
}

fn builtin_has_method(cx &Checker, actual UInt32, mname &String) Bool {
	head := if is_list_ty(actual) {
		"List"
	} else if is_map_ty(actual) {
		"Map"
	} else if is_set_ty(actual) {
		"Set"
	} else if actual == TY_BYTES {
		"Bytes"
	} else if actual == TY_BYTES_BUILDER {
		"BytesBuilder"
	} else if actual == TY_STRING {
		"String"
	} else {
		""
	}
	if head.is_empty() { return false }
	if mname == "clone" or mname == "equals" or mname == "hash" { return true }

	return declared_methods(cx.stdlib_sources, head).contains(mname)
}

// Whether `actual` satisfies every required operation of interface `expected` with
// matching parameter and return types.
fn implements_iface(var cx &Checker, actual, expected UInt32) Bool {
	if actual == TY_ANY or actual == TY_ERROR or actual == TY_NEVER { return true }
	if actual == TY_NULL { return false }

	isid := struct_idx(expected)
	if isid < 0 or isid >= cx.hir.structs.length().to_int_wrapping() { return true }

	exp_st := cx.hir.structs[isid].clone()
	if cx.is_free_type_variable(expected) or is_bounded_type_var(cx, expected) {
		return false
	}

	ops := exp_st.iface_methods
	if is_fn_ty(actual) or cx.is_free_type_variable(actual) {
		return ops.is_empty()
	}
	if is_bounded_type_var(cx, actual) {
		return (
			ops.is_empty()
			or bounded_var_bounds(cx, actual).contains(declared_name(exp_st.name))
		)
	}
	if cx.iface_types.contains(actual) {
		return ops.is_empty()
	}

	ename := declared_name(exp_st.name)
	if ename == "Equal" {
		return not is_fn_ty(actual)
	}
	if (
		ename == "Comparable"
		and (
			is_int_type(actual) or is_float_type(actual) or actual == TY_STRING
			or actual == TY_BOOL
		)
	) {
		return true
	}
	if ename == "Clonable" {
		return not cx.needs_close(actual)
	}
	if (
		ename == "Stringable"
		and (
			is_int_type(actual) or is_float_type(actual) or actual == TY_STRING
			or actual == TY_BOOL
		)
	) {
		return true
	}
	if ops.is_empty() { return true }

	for fid in ops {
		if fid.to_int() >= cx.hir.funcs.length().to_int_wrapping() { continue }

		op := cx.hir.funcs[fid.to_int()]
		at := op.name.last_index_of("__") or 0
		mname := op.name.slice(at + 2, op.name.length())
		found := cx.lookup_method_fn(actual, mname)
		if (
			(is_list_ty(actual) or is_map_ty(actual) or is_set_ty(actual))
			and (
				member_names(cx, actual).contains(mname)
				or builtin_has_method(cx, actual, mname)
			)
		) {
			continue
		}

		if found == null or found.to_int() >= cx.hir.funcs.length().to_int_wrapping() {
			if (
				fid.to_int() < cx.body_nodes.length().to_int_wrapping()
				and cx.body_nodes[fid.to_int()] != AST_NONE
			) {
				continue
			}
			if (
				not is_struct_ty(actual)
				and not is_enum_ty(actual)
				and (
					member_names(cx, actual).contains(mname)
					or builtin_has_method(cx, actual, mname)
				)
			) {
				continue
			}

			return false
		}

		have := cx.hir.funcs[found.to_int()]
		if have.param_types.length() != op.param_types.length() { return false }
		if have.ret_borrow != op.ret_borrow { return false }

		want_ret := bind_iface_self(op.ret_type, expected, actual)
		if (
			want_ret != TY_ERROR and have.ret_type != TY_ERROR
			and have.ret_type != want_ret
		) {
			return false
		}

		for pi in 1..op.param_types.length().to_int_wrapping() {
			want_p := bind_iface_self(op.param_types[pi], expected, actual)
			if (
				want_p != TY_ERROR and have.param_types[pi] != TY_ERROR
				and have.param_types[pi] != want_p
			) {
				return false
			}
		}
	}

	return true
}

export fn raw_literal_text(cx &Checker, span &Span) String {
	f := span.file.to_int()
	if f < 0 or f >= cx.sources.length().to_int_wrapping() { return "" }

	src := cx.sources[f]
	s := span.start.to_int()
	e := span.end.to_int()
	if s < 0 or e <= s or e > src.length().to_int_wrapping() { return "" }

	return src.slice(s.to_uint64_wrapping(), e.to_uint64_wrapping()).replace(
		"_", ""
	).trim().clone()
}

fn strip_leading_zeros(s &String) String {
	var i = 0
	while (
		i + 1 < s.length().to_int_wrapping()
		and s.slice(i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping()) == "0"
	) {
		i += 1
	}
	return s.slice(i.to_uint64_wrapping(), s.length())
}

fn unsigned_str_gt(a, b &String) Bool {
	na := strip_leading_zeros(a)
	nb := strip_leading_zeros(b)
	if na.length() != nb.length() { return na.length() > nb.length() }

	return na > nb
}

export fn int_lit_exceeds_i64(raw &String) Bool {
	if raw.is_empty() or raw.starts_with("-") { return false }

	if raw.starts_with("0x") or raw.starts_with("0X") {
		d := strip_leading_zeros(raw.slice(2, raw.length()))
		if d.length() > 16 { return true }
		if d.length() < 16 { return false }

		first := d.slice(0, 1)
		return first >= "8"
	}

	if raw.starts_with("0b") or raw.starts_with("0B") {
		return strip_leading_zeros(raw.slice(2, raw.length())).length() > 63
	}
	if raw.starts_with("0o") or raw.starts_with("0O") {
		return strip_leading_zeros(raw.slice(2, raw.length())).length() > 21
	}

	return unsigned_str_gt(raw, "9223372036854775807")
}

fn int_lit_exceeds_u64(raw &String) Bool {
	if raw.is_empty() or raw.starts_with("-") { return false }
	if raw.starts_with("0x") or raw.starts_with("0X") {
		return strip_leading_zeros(raw.slice(2, raw.length())).length() > 16
	}
	if raw.starts_with("0b") or raw.starts_with("0B") {
		return strip_leading_zeros(raw.slice(2, raw.length())).length() > 64
	}

	if raw.starts_with("0o") or raw.starts_with("0O") {
		d := strip_leading_zeros(raw.slice(2, raw.length()))
		if d.length() != 22 { return d.length() > 22 }

		return d > "1777777777777777777777"
	}

	return unsigned_str_gt(raw, "18446744073709551615")
}

// Removes a provisional signed 64-bit range diagnostic at `lit_span` once the
// literal is coerced to `UInt64`, so `check_int_lit_range` judges it against
// `UInt64` bounds.
fn cancel_i64_range_diag(var cx &Checker, lit_span &Span) Void {
	var i = cx.hir.diags.length().to_int_wrapping() - 1

	while i >= 0 {
		d := cx.hir.diags[i]
		if (
			d.code == "MS3070" and d.span.start == lit_span.start
			and d.span.end == lit_span.end and d.span.file == lit_span.file
			and d.message.starts_with("Int literal is outside signed 64-bit range")
		) {
			void cx.hir.diags.remove(i.to_uint64_wrapping())
		}
		i -= 1
	}
}

export fn check_int_lit_range(
	var cx &Checker, v Int, expected UInt32, span &Span
) Void {
	if expected == TY_INT { return }

	if expected == TY_UINT64 {
		raw := raw_literal_text(cx, span)
		clean := raw.replace("_", "")
		high_u64 := (
			not clean.is_empty()
			and not clean.starts_with("-")
			and (
				clean.starts_with("0x") or clean.starts_with("0X")
				or clean.starts_with("0b") or clean.starts_with("0B")
				or clean.starts_with("0o") or clean.starts_with("0O")
				or clean.length() > 19
				or (clean.length() == 19 and clean >= "9223372036854775808")
			)
		)

		if raw.starts_with("-") or (v < 0 and not raw.is_empty() and not high_u64) {
			cx.report(
				span.clone(),
				"MS3070",
				f"literal {v} is out of range for UInt64; use a value between 0 and 18446744073709551615",
			)
		} else if not raw.is_empty() and int_lit_exceeds_u64(raw) {
			cx.report(
				span.clone(),
				"MS3070",
				f"literal {raw} is out of range for UInt64; use a value between 0 and 18446744073709551615",
			)
		}

		return
	}

	var lo = 0
	var hi = 0

	if expected == TY_INT8 {
		lo = -128
		hi = 127
	} else if expected == TY_INT16 {
		lo = -32768
		hi = 32767
	} else if expected == TY_INT32 {
		lo = -2147483648
		hi = 2147483647
	} else if expected == TY_UINT8 {
		lo = 0
		hi = 255
	} else if expected == TY_UINT16 {
		lo = 0
		hi = 65535
	} else if expected == TY_UINT32 {
		lo = 0
		hi = 4294967295
	} else {
		return
	}

	if v < lo or v > hi {
		cx.report(
			span.clone(),
			"MS3070",
			f"literal {v} is out of range for {type_show(cx.hir, expected)}; use a value between {lo} and {hi}",
		)
	}
}

export fn check_float32_lit_range(var cx &Checker, text &String, span &Span) Void {
	var clean = text.replace("_", "")
	if clean.starts_with("+") {
		clean = clean.slice(1, clean.length())
	}

	parsed := parse[Float32](clean)
	if parsed.is_error() or not parsed.get().is_finite() {
		cx.report(
			span.clone(),
			"MS3070",
			"Float literal is outside finite binary32 range; use a smaller magnitude (about 3.4e38 at most)",
		)
	}
}

export fn coerce_expr(var cx &Checker, node, expected UInt32, span Span) UInt32 {
	if node == HIR_NONE or expected == TY_ERROR { return node }

	ety := cx.hir.ty(node)
	if ety == expected or ety == TY_ERROR or ety == TY_NEVER { return node }

	if (
		is_enum_ty(ety) and is_enum_ty(expected) and cx.hir.tag(node) == HK_ENUM_INIT
		and cx.hir.enums[enum_idx(expected)].generic_base == enum_idx(ety).to_uint32()
	) {
		// A case that fixed none of its enum's arguments takes the expected instance.
		cx.hir.tys[node.to_int().to_uint64_wrapping()] = expected
		cx.hir.a[node.to_int().to_uint64_wrapping()] = (
			enum_idx(expected).to_uint32() or 0
		)
		return node
	}

	if (
		ety == TY_FLOAT64 and expected == TY_FLOAT32
		and cx.hir.tag(node) == HK_FLOAT_LIT
	) {
		literal := cx.hir.strings.get(cx.hir.lhs(node)).clone()
		check_float32_lit_range(cx, literal, span.clone())
		return cx.hir.add_node(HK_FLOAT_LIT, TY_FLOAT32, cx.hir.lhs(node), 0, span)
	}

	if cx.iface_types.contains(expected) {
		if not implements_iface(cx, ety, expected) { return node }

		isid := struct_idx(expected)
		var methods = List[UInt32]()

		if is_struct_ty(ety) {
			cs_name := cx.hir.structs[struct_idx(ety)].name.clone()
			imethods := cx.hir.structs[isid].iface_methods.clone()

			for mfid in imethods {
				full := cx.hir.funcs[mfid.to_int()].name
				sep := full.last_index_of("__")

				if sep != null {
					mname := full.slice(sep + 2, full.length())
					cfid := cx.fn_id(f"{cs_name}__{mname}")

					if cfid != null {
						cx.pending_funcs.append(cfid)
						methods.append(cfid)
					}
				}
			}
		}

		if is_struct_ty(ety) {
			cx.ensure_struct_close_fn(struct_idx(ety), span.clone())
		}
		cx.pending_iface_boxes.append(ety)
		cx.pending_iface_boxes.append(isid.to_uint32() or 0)

		boxed := cx.hir.add_node(
			HK_IFACE_BOX, expected, node, isid.to_uint32() or 0, span
		)
		cx.hir.iface_box_methods[boxed] = methods
		return boxed
	}

	if (
		(is_list_ty(expected) or expected == TY_BYTES)
		and cx.hir.tag(node) == HK_LIST_NEW and ety == TY_ANY
	) {
		return cx.hir.add_node(HK_LIST_NEW, expected, 0, 0, span)
	}

	if (
		(is_list_ty(expected) or expected == TY_BYTES)
		and cx.hir.tag(node) == HK_LIST_LIT
	) {
		exp_elem := if expected == TY_BYTES {
			TY_UINT8
		} else {
			cx.list_elem(expected)
		}
		ex := cx.hir.lhs(node).to_int()
		cnt := cx.hir.extra[ex].to_int()
		var new_elems = List[UInt32]()
		var all_ok = true

		for k in 0..cnt {
			ce := coerce_expr(cx, cx.hir.extra[ex + 1 + k], exp_elem, span.clone())
			if cx.hir.ty(ce) != exp_elem { all_ok = false }
			new_elems.append(ce)
		}

		if all_ok {
			hir_ex := cx.hir.push_extra(new_elems.length().to_uint32() or 0)
			for e in new_elems { void cx.hir.push_extra(e) }
			return cx.hir.add_node(HK_LIST_LIT, expected, hir_ex, 0, span)
		}
	}

	if is_map_ty(expected) and cx.hir.tag(node) == HK_MAP_NEW and ety == TY_ANY {
		return cx.hir.add_node(HK_MAP_NEW, expected, 0, 0, span)
	}

	if is_result_ty(expected) {
		if cx.hir.tag(node) == HK_RES_ERR {
			err_ty := cx.result_err(expected)
			inner := coerce_expr(cx, cx.hir.lhs(node), err_ty, span.clone())
			if cx.hir.ty(inner) == err_ty {
				return cx.hir.add_node(HK_RES_ERR, expected, inner, 0, span)
			}

			return node
		}

		ok_ty := cx.result_ok(expected)

		if cx.hir.tag(node) == HK_RES_OK {
			raw_inner := cx.hir.lhs(node)

			if raw_inner == HIR_NONE {
				if ok_ty == TY_VOID {
					return cx.hir.add_node(HK_RES_OK, expected, HIR_NONE, 0, span)
				}
				return node
			}

			inner := coerce_expr(cx, raw_inner, ok_ty, span.clone())
			if cx.hir.ty(inner) == ok_ty {
				return cx.hir.add_node(HK_RES_OK, expected, inner, 0, span)
			}

			return node
		}

		return node
	}

	if is_nullable_ty(expected) {
		if ety == TY_NULL {
			return cx.hir.add_node(HK_NULL, expected, 0, 0, span)
		}

		inner := nullable_inner(expected)
		coerced := coerce_expr(cx, node, inner, span.clone())
		if cx.hir.ty(coerced) == inner {
			return cx.hir.add_node(HK_NULLABLE_WRAP, expected, coerced, 0, span)
		}

		return node
	}

	if cx.hir.tag(node) == HK_INT_LIT and is_int_type(expected) {
		v := cx.hir.ints[cx.hir.lhs(node).to_int()]
		lit_span := cx.hir.spans[node.to_int()].clone()
		if expected == TY_UINT64 {
			cancel_i64_range_diag(cx, lit_span)
		}
		check_int_lit_range(cx, v, expected, lit_span)
		return cx.hir.add_node(HK_INT_LIT, expected, cx.hir.lhs(node), 0, lit_span)
	}

	if (
		cx.hir.tag(node) == HK_INT_LIT and is_float_type(expected)
		and not cx.type_subst.is_empty()
	) {
		v := cx.hir.ints[cx.hir.lhs(node).to_int()]
		lit_span := cx.hir.spans[node.to_int()].clone()
		sid := cx.hir.strings.intern(f"{v}.0")
		return cx.hir.add_node(HK_FLOAT_LIT, expected, sid, 0, lit_span)
	}

	if cx.hir.tag(node) == HK_FLOAT_LIT and is_float_type(expected) {
		if expected == TY_FLOAT32 {
			literal := cx.hir.strings.get(cx.hir.lhs(node)).clone()
			check_float32_lit_range(cx, literal, span)
		}

		return cx.hir.add_node(HK_FLOAT_LIT, expected, cx.hir.lhs(node), 0, span)
	}

	if (
		(cx.hir.tag(node) == HK_IF or cx.hir.tag(node) == HK_NEG_CHECKED)
		and (
			(ety == TY_INT and is_int_type(expected))
			or (ety == TY_FLOAT64 and expected == TY_FLOAT32)
		)
	) {
		return cx.hir.add_node(HK_CAST, expected, node, 0, span)
	}
	if is_fn_ty(ety) and is_fn_ty(expected) {
		return coerce_fn_modes(cx, node, ety, expected, span)
	}

	return node
}

// Wraps a function value whose plain parameters stand where `var`, `move` or `hold`
// parameters are expected; a `move` parameter is closed when the wrapper returns.
fn coerce_fn_modes(var cx &Checker, node, ety, expected UInt32, span Span) UInt32 {
	ai := fn_ty_idx(ety)
	ei := fn_ty_idx(expected)
	ap := cx.hir.fn_sig_params[ai].clone()
	ep := cx.hir.fn_sig_params[ei].clone()
	ret_ty := cx.hir.fn_sig_rets[ei]
	if ap.length() != ep.length() or cx.hir.fn_sig_rets[ai] != ret_ty { return node }

	apvars := cx.hir.fn_sig_param_vars[ai].clone()
	epvars := cx.hir.fn_sig_param_vars[ei].clone()
	apmodes := cx.hir.fn_sig_param_modes[ai].clone()
	epmodes := cx.hir.fn_sig_param_modes[ei].clone()

	for k in 0..ap.length().to_int_wrapping() {
		if ap[k] != ep[k] { return node }

		av := k < apvars.length().to_int_wrapping() and apvars[k]
		ev := k < epvars.length().to_int_wrapping() and epvars[k]
		am := if k < apmodes.length().to_int_wrapping() { apmodes[k] } else { 0 }
		em := if k < epmodes.length().to_int_wrapping() { epmodes[k] } else { 0 }
		plain := not av and am == 0
		if not plain and (av != ev or am != em) { return node }
	}

	env_sid := cx.hir.structs.length().to_uint32() or 0
	env_ty := TY_STRUCT_BASE + env_sid
	cx.hir.structs.append(HirStruct(
		id: env_sid, name: f"__fc_env_{env_sid}", field_names: ["__fn"],
		field_types: [ety], field_defaults: [HIR_NONE]
	))
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(-1)
	cx.struct_method_decls.append([])

	env_ex := cx.hir.push_extra(1)
	void cx.hir.push_extra(node)

	env_init := cx.hir.add_node(HK_STRUCT_INIT, env_ty, env_sid, env_ex, span.clone())
	env_get := cx.hir.add_node(HK_LOCAL_GET, env_ty, 0, 0, span.clone())
	inner_get := cx.hir.add_node(HK_FIELD_GET, ety, env_get, 0, span.clone())
	var wpnames = ["__env"]
	var wptypes = [env_ty]
	var wpvars = [true]
	var wpmodes List[UInt32] = [0]
	var wpdefs = [HIR_NONE]
	var call_args = List[UInt32]()

	for k in 0..ep.length().to_int_wrapping() {
		ev := k < epvars.length().to_int_wrapping() and epvars[k]
		em := if k < epmodes.length().to_int_wrapping() { epmodes[k] } else { 0 }
		av := k < apvars.length().to_int_wrapping() and apvars[k]
		wpnames.append(f"__p{k}")
		wptypes.append(ep[k])
		wpvars.append(ev)
		wpmodes.append(em)
		wpdefs.append(HIR_NONE)

		hk_arg := if av { HK_LOCAL_ADDR } else { HK_LOCAL_GET }
		call_args.append(
			cx.hir.add_node(
				hk_arg, ep[k], (k + 1).to_uint32() or 0, 0, span.clone()
			)
		)
	}

	cex := cx.hir.push_extra(call_args.length().to_uint32() or 0)
	for ca in call_args { void cx.hir.push_extra(ca) }

	call_h := cx.hir.add_node(HK_INDIRECT_CALL, ret_ty, inner_get, cex, span.clone())
	stmt_h := if ret_ty == TY_VOID {
		cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone())
	} else {
		cx.hir.add_node(HK_RETURN, TY_VOID, call_h, 0, span.clone())
	}
	bex := cx.hir.push_extra(stmt_h)
	blk_h := cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span.clone())
	wfid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(HirFunc(
		id: wfid, name: f"__fc_{wfid}", exported: false, is_extern: false, purity: 0,
		param_names: wpnames.clone(), param_types: wptypes.clone(), ret_type: ret_ty,
		local_names: wpnames, local_types: wptypes, local_mut: wpvars.clone(),
		body: blk_h, span: span.clone(), param_is_var: wpvars, param_modes: wpmodes,
		param_defaults: wpdefs
	))
	return cx.hir.add_node(HK_CLOSURE, expected, wfid, env_init, span)
}
