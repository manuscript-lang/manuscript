// Equality and to_string emission.
import (
	derive_fn, derived_call from "./check_derived.ms",
	emit_int_method from "./check_methods_num.ms",
	Checker from "./check_state.ms",
	set_elem from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_CALL,
	HK_CAST,
	HK_CMP_EQ,
	HK_CMP_GT,
	HK_CMP_LT,
	HK_ENUM_FIELD,
	HK_ENUM_TAG,
	HK_EXPR_STMT,
	HK_FIELD_GET,
	HK_FLOAT_TO_STR,
	HK_IF,
	HK_IFACE_TO_STRING,
	HK_INT_TO_STR,
	HK_IS_NOT_NULL,
	HK_LIST_GET,
	HK_LIST_LEN,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_CONTAINS,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_LEN,
	HK_NOT,
	HK_NULLABLE_UNWRAP,
	HK_RES_IS_OK,
	HK_RES_UNWRAP_ERR,
	HK_RES_UNWRAP_OK,
	HK_STR_CONCAT,
	HK_STR_EQ,
	HK_STR_IS_EMPTY,
	HK_WHILE from "./hir.ms",
	TY_BOOL,
	TY_BYTES,
	TY_INT,
	TY_INT32,
	TY_STRING,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	enum_idx,
	is_enum_ty,
	is_float_type,
	is_fn_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	make_nullable_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	Span from "@syntax/span.ms",
)

// The equality of two records, field by field: `p` holds the two parameters.
fn equal_fields(var cx Checker, ty UInt32, p List[UInt32], span Span) UInt32 {
	st := cx.hir.structs[struct_idx(ty)].clone()
	var acc = HIR_NONE

	for fi in 0..st.field_names.length() {
		fty := st.field_types[fi]
		ga := cx.hir.add_node(HK_LOCAL_GET, ty, p[0], 0, span.clone())
		gb := cx.hir.add_node(HK_LOCAL_GET, ty, p[1], 0, span.clone())
		fa := cx.hir.add_node(HK_FIELD_GET, fty, ga, fi.to_uint32() or 0, span.clone())
		fb := cx.hir.add_node(HK_FIELD_GET, fty, gb, fi.to_uint32() or 0, span.clone())
		feq := emit_equal(cx, fa, fb, fty, span.clone())
		acc = if acc == HIR_NONE {
			feq
		} else {
			cx.hir.add_node(HK_AND, TY_BOOL, acc, feq, span.clone())
		}
	}

	return acc
}

fn equal_enum_cases(var cx Checker, ty UInt32, p List[UInt32], span Span) UInt32 {
	en := cx.hir.enums[enum_idx(ty)].clone()
	ga0 := cx.hir.add_node(HK_LOCAL_GET, ty, p[0], 0, span.clone())
	gb0 := cx.hir.add_node(HK_LOCAL_GET, ty, p[1], 0, span.clone())
	ta := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, ga0, 0, span.clone())
	tb := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, gb0, 0, span.clone())
	same_tag := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ta, tb, span.clone())
	var payload_eq = cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
	var cidx = en.case_field_types.length() - 1

	while cidx >= 0 {
		cfts := en.case_field_types[cidx]

		if not cfts.is_empty() {
			var ceq = HIR_NONE

			for fi in 0..cfts.length() {
				ga := cx.hir.add_node(HK_LOCAL_GET, ty, p[0], 0, span.clone())
				gb := cx.hir.add_node(HK_LOCAL_GET, ty, p[1], 0, span.clone())
				off := en.case_flat_offsets[cidx] + (fi.to_uint32() or 0)
				fa := cx.hir.add_node(HK_ENUM_FIELD, cfts[fi], ga, off, span.clone())
				fb := cx.hir.add_node(HK_ENUM_FIELD, cfts[fi], gb, off, span.clone())
				feq := emit_equal(cx, fa, fb, cfts[fi], span.clone())
				ceq = if ceq == HIR_NONE {
					feq
				} else {
					cx.hir.add_node(HK_AND, TY_BOOL, ceq, feq, span.clone())
				}
			}

			ga_t := cx.hir.add_node(HK_LOCAL_GET, ty, p[0], 0, span.clone())
			tag_v := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, ga_t, 0, span.clone())
			c_lit := cx.emit_int_lit(TY_INT32, cidx, span.clone())
			is_c := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, tag_v, c_lit, span.clone())
			iex := cx.hir.push_extra(ceq)
			_e := cx.hir.push_extra(payload_eq)
			payload_eq = cx.hir.add_node(HK_IF, TY_BOOL, is_c, iex, span.clone())
		}

		cidx -= 1
	}

	return cx.hir.add_node(HK_AND, TY_BOOL, same_tag, payload_eq, span.clone())
}

export fn emit_equal(var cx Checker, lhs, rhs, ty UInt32, move span Span) UInt32 {
	// A type that declares its own `equals` compares through it.
	if is_struct_ty(ty) or is_enum_ty(ty) {
		own := cx.lookup_method_fn(ty, "equals")

		if own != null {
			cx.pending_funcs.append(own)

			cex := cx.hir.push_extra(2)
			_l := cx.hir.push_extra(lhs)
			_r := cx.hir.push_extra(rhs)
			return cx.hir.add_node(HK_CALL, TY_BOOL, own, cex, span)
		}

		if is_struct_ty(ty) {
			st := cx.hir.structs[struct_idx(ty)]

			if st.is_word or st.is_opaque {
				cmp := cx.lookup_method_fn(ty, "compare")

				if cmp != null {
					cx.pending_funcs.append(cmp)

					cex := cx.hir.push_extra(2)
					_l := cx.hir.push_extra(lhs)
					_r := cx.hir.push_extra(rhs)
					cv := cx.hir.add_node(HK_CALL, TY_INT, cmp, cex, span.clone())
					z := cx.emit_int_lit(TY_INT, 0, span.clone())
					return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, cv, z, span)
				}
			}
		}
	}

	if ty == TY_STRING {
		return cx.hir.add_node(HK_STR_EQ, TY_BOOL, lhs, rhs, span)
	}

	if is_list_ty(ty) or ty == TY_BYTES {
		elem_ty := if ty == TY_BYTES {
			TY_UINT8
		} else {
			cx.list_elem(ty)
		}
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_compiler(f"__eqb_{tag_n}", ty, false)
		len_id := cx.declare_compiler(f"__eqn_{tag_n}", TY_INT, false)
		idx_id := cx.declare_compiler(f"__eqi_{tag_n}", TY_INT, true)
		ok_id := cx.declare_compiler(f"__eqr_{tag_n}", TY_BOOL, true)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		la := cx.hir.add_node(HK_LIST_LEN, TY_INT, ga0, 0, span.clone())
		lb := cx.hir.add_node(HK_LIST_LEN, TY_INT, gb0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, la, span.clone())
		gn0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		same_len := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, gn0, lb, span.clone())
		d_ok := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ok_id, same_len, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_ok0 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, ok_id, 0, span.clone())
		gi0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		gn1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		lt_n := cx.hir.add_node(HK_CMP_LT, TY_BOOL, gi0, gn1, span.clone())
		wcond := cx.hir.add_node(HK_AND, TY_BOOL, g_ok0, lt_n, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gi1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		ea := cx.hir.add_node(HK_LIST_GET, elem_ty, ga1, gi1, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		gi2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		eb := cx.hir.add_node(HK_LIST_GET, elem_ty, gb1, gi2, span.clone())
		eq_el := emit_equal(cx, ea, eb, elem_ty, span.clone())
		s_ok := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, ok_id, eq_el, span.clone())
		gi3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, gi3, one, span.clone())
		s_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wb := cx.emit_block_expr(TY_VOID, [s_ok, s_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, wcond, wb, span.clone())
		res_g := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, ok_id, 0, span.clone())
		return cx.emit_block_expr(
			TY_BOOL,
			[d_a, d_b, d_len, d_ok, d_i, wloop, res_g],
			span,
		)
	}

	if is_nullable_ty(ty) {
		inner := nullable_inner(ty)
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_compiler(f"__eqb_{tag_n}", ty, false)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ha := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, ga0, 0, span.clone())
		hb := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, gb0, 0, span.clone())
		both := cx.hir.add_node(HK_AND, TY_BOOL, ha, hb, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ua := cx.hir.add_node(HK_NULLABLE_UNWRAP, inner, ga1, 0, span.clone())
		ub := cx.hir.add_node(HK_NULLABLE_UNWRAP, inner, gb1, 0, span.clone())
		eq_in := emit_equal(cx, ua, ub, inner, span.clone())
		ga2 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb2 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ha2 := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, ga2, 0, span.clone())
		hb2 := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, gb2, 0, span.clone())
		na := cx.hir.add_node(HK_NOT, TY_BOOL, ha2, 0, span.clone())
		nb := cx.hir.add_node(HK_NOT, TY_BOOL, hb2, 0, span.clone())
		neither := cx.hir.add_node(HK_AND, TY_BOOL, na, nb, span.clone())
		iex := cx.hir.push_extra(eq_in)
		_e := cx.hir.push_extra(neither)
		res := cx.hir.add_node(HK_IF, TY_BOOL, both, iex, span.clone())
		return cx.emit_block_expr(TY_BOOL, [d_a, d_b, res], span)
	}

	if is_struct_ty(ty) {
		if cx.hir.structs[struct_idx(ty)].field_names.is_empty() {
			return cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span)
		}
		return derived_call(
			cx,
			"eq",
			ty,
			TY_BOOL,
			["__a", "__b"],
			equal_fields,
			[lhs, rhs],
			span,
		)
	}

	if is_enum_ty(ty) {
		en := cx.hir.enums[enum_idx(ty)].clone()

		if en.flat_field_types.is_empty() {
			ta := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, lhs, 0, span.clone())
			tb := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, rhs, 0, span.clone())
			return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ta, tb, span)
		}

		return derived_call(
			cx,
			"eq",
			ty,
			TY_BOOL,
			["__a", "__b"],
			equal_enum_cases,
			[lhs, rhs],
			span,
		)
	}

	if is_result_ty(ty) {
		ok_ty := cx.result_ok(ty)
		err_ty := cx.result_err(ty)
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_compiler(f"__eqb_{tag_n}", ty, false)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		oa := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, ga0, 0, span.clone())
		ob := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, gb0, 0, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ua := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, ga1, 0, span.clone())
		ub := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, gb1, 0, span.clone())
		eq_ok := if ok_ty == TY_VOID {
			cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		} else {
			emit_equal(cx, ua, ub, ok_ty, span.clone())
		}
		f_lit0 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		iex_ok := cx.hir.push_extra(eq_ok)
		_e0 := cx.hir.push_extra(f_lit0)
		when_oa := cx.hir.add_node(HK_IF, TY_BOOL, ob, iex_ok, span.clone())
		gb2 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ob2 := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, gb2, 0, span.clone())
		ga3 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb3 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ea := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, ga3, 0, span.clone())
		eb := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, gb3, 0, span.clone())
		eq_err := emit_equal(cx, ea, eb, err_ty, span.clone())
		f_lit1 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		iex_err := cx.hir.push_extra(f_lit1)
		_e1 := cx.hir.push_extra(eq_err)
		when_not_oa := cx.hir.add_node(HK_IF, TY_BOOL, ob2, iex_err, span.clone())
		iex := cx.hir.push_extra(when_oa)
		_e2 := cx.hir.push_extra(when_not_oa)
		res := cx.hir.add_node(HK_IF, TY_BOOL, oa, iex, span.clone())
		return cx.emit_block_expr(TY_BOOL, [d_a, d_b, res], span)
	}

	// A map or set compares by contents, regardless of order: the same length, and
	// every key of the left is in the right, with an equal value for a map.
	if is_map_ty(ty) or is_set_ty(ty) {
		kt := if is_set_ty(ty) {
			set_elem(cx, ty)
		} else {
			cx.map_key(ty)
		}
		klty := cx.intern_list_ty(kt)
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_compiler(f"__eqb_{tag_n}", ty, false)
		ks_id := cx.declare_compiler(f"__eqk_{tag_n}", klty, false)
		len_id := cx.declare_compiler(f"__eqn_{tag_n}", TY_INT, false)
		idx_id := cx.declare_compiler(f"__eqi_{tag_n}", TY_INT, true)
		ok_id := cx.declare_compiler(f"__eqr_{tag_n}", TY_BOOL, true)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		keys_h := cx.hir.add_node(HK_MAP_KEYS, klty, ga0, 0, span.clone())
		d_ks := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, keys_h, span.clone())
		gk0 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		len_h := cx.hir.add_node(HK_LIST_LEN, TY_INT, gk0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, len_h, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		la := cx.hir.add_node(HK_MAP_LEN, TY_INT, ga1, 0, span.clone())
		lb := cx.hir.add_node(HK_MAP_LEN, TY_INT, gb1, 0, span.clone())
		same_len := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, la, lb, span.clone())
		d_ok := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ok_id, same_len, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_ok0 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, ok_id, 0, span.clone())
		gi0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		gn0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		lt_n := cx.hir.add_node(HK_CMP_LT, TY_BOOL, gi0, gn0, span.clone())
		wcond := cx.hir.add_node(HK_AND, TY_BOOL, g_ok0, lt_n, span.clone())
		gk1 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		gi1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		key_v := cx.hir.add_node(HK_LIST_GET, kt, gk1, gi1, span.clone())
		k_id := cx.declare_compiler(f"__eqkv_{tag_n}", kt, false)
		d_kv := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, key_v, span.clone())
		gb2 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		gkv0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		has := cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, gb2, gkv0, span.clone())
		var both = has

		if is_map_ty(ty) {
			vt := cx.map_val(ty)
			ga2 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
			gkv1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			got_a := cx.hir.add_node(
				HK_MAP_GET,
				make_nullable_ty(vt),
				ga2,
				gkv1,
				span.clone(),
			)
			gb3 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
			gkv2 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			got_b := cx.hir.add_node(
				HK_MAP_GET,
				make_nullable_ty(vt),
				gb3,
				gkv2,
				span.clone(),
			)
			va := if is_nullable_ty(vt) {
				got_a
			} else {
				cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, got_a, 0, span.clone())
			}
			vb := if is_nullable_ty(vt) {
				got_b
			} else {
				cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, got_b, 0, span.clone())
			}
			eq_v := emit_equal(cx, va, vb, vt, span.clone())
			f_lit := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
			iex := cx.hir.push_extra(eq_v)
			_e := cx.hir.push_extra(f_lit)
			both = cx.hir.add_node(HK_IF, TY_BOOL, has, iex, span.clone())
		}

		s_ok := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, ok_id, both, span.clone())
		gi2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, gi2, one, span.clone())
		s_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wb := cx.emit_block_expr(TY_VOID, [d_kv, s_ok, s_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, wcond, wb, span.clone())
		res_g := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, ok_id, 0, span.clone())
		return cx.emit_block_expr(
			TY_BOOL,
			[d_a, d_b, d_ks, d_len, d_ok, d_i, wloop, res_g],
			span,
		)
	}

	return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, lhs, rhs, span)
}

// The text of a record, TypeName(f0: v0, f1: v1), fields sorted by name: `p` holds the
// parameter.
fn display_type_name(name String) String {
	var disp = name.clone()

	if disp.starts_with("m") {
		sep := disp.index_of("__")
		if sep != null {
			disp = disp.slice(sep + 2, disp.length())
		}
	}

	m_idx := disp.index_of("__M")
	if m_idx != null {
		disp = disp.slice(0, m_idx)
	}
	return disp
}

fn enum_text(var cx Checker, ety UInt32, p List[UInt32], span Span) UInt32 {
	en := cx.hir.enums[enum_idx(ety)].clone()
	disp_name := display_type_name(en.name)
	if en.is_opaque {
		return cx.emit_str_lit(disp_name, span.clone())
	}

	var acc = cx.emit_str_lit("", span.clone())
	var cidx = en.case_names.length() - 1

	while cidx >= 0 {
		cname := en.case_names[cidx]
		cfts := en.case_field_types[cidx]
		var cs = HIR_NONE

		if cfts.is_empty() {
			cs = cx.emit_str_lit(f"{disp_name}.{cname}", span.clone())
		} else {
			cs = cx.emit_str_lit(f"{disp_name}.{cname}(", span.clone())

			for fi in 0..cfts.length() {
				if fi > 0 {
					p_lit := cx.emit_str_lit(", ", span.clone())
					cs = cx.hir.add_node(
						HK_STR_CONCAT,
						TY_STRING,
						cs,
						p_lit,
						span.clone(),
					)
				}

				g_e := cx.hir.add_node(HK_LOCAL_GET, ety, p[0], 0, span.clone())
				ef := cx.hir.add_node(
					HK_ENUM_FIELD,
					cfts[fi],
					g_e,
					en.case_flat_offsets[cidx] + (
						fi.to_uint32()
						or 0
					),
					span.clone(),
				)
				fstr := emit_nested_to_string(cx, ef, cfts[fi], span.clone())
				if fstr != HIR_NONE {
					cs = cx.hir.add_node(
						HK_STR_CONCAT,
						TY_STRING,
						cs,
						fstr,
						span.clone(),
					)
				}
			}

			cl := cx.emit_str_lit(")", span.clone())
			cs = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, cs, cl, span.clone())
		}

		g_et := cx.hir.add_node(HK_LOCAL_GET, ety, p[0], 0, span.clone())
		tag_v := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, g_et, 0, span.clone())
		c_lit := cx.emit_int_lit(TY_INT32, cidx, span.clone())
		is_c := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, tag_v, c_lit, span.clone())
		iex := cx.hir.push_extra(cs)
		_e := cx.hir.push_extra(acc)
		acc = cx.hir.add_node(HK_IF, TY_STRING, is_c, iex, span.clone())
		cidx -= 1
	}

	return acc
}

fn emit_nested_to_string(var cx Checker, eh, ety UInt32, move span Span) UInt32 {
	if ety == TY_STRING {
		tag_n := cx.hir.tags.length()
		sid := cx.declare_compiler(f"__ns_{tag_n}", TY_STRING, false)
		d_s := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, sid, eh, span.clone())
		g0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, sid, 0, span.clone())
		empty_lit := cx.emit_str_lit("", span.clone())
		is_empty := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, g0, empty_lit, span.clone())
		quoted := cx.emit_str_lit("\"\"", span.clone())
		g1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, sid, 0, span.clone())
		iex := cx.hir.push_extra(quoted)
		_e := cx.hir.push_extra(g1)
		if_n := cx.hir.add_node(HK_IF, TY_STRING, is_empty, iex, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, if_n, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [d_s, fin], span)
	}

	return emit_to_string(cx, eh, ety, span)
}

fn record_text(var cx Checker, ety UInt32, p List[UInt32], span Span) UInt32 {
	st := cx.hir.structs[struct_idx(ety).to_int()].clone()
	disp_name := display_type_name(st.name)
	if st.is_opaque { return cx.emit_str_lit(disp_name, span.clone()) }

	var order = (0..st.field_names.length()).map(fi => fi)

	for a_i in 0..order.length() {
		for b_i in (a_i + 1)..order.length() {
			if st.field_names[order[b_i]] < st.field_names[order[a_i]] {
				tmp := order[a_i]
				order[a_i] = order[b_i]
				order[b_i] = tmp
			}
		}
	}

	var acc = cx.emit_str_lit(f"{disp_name}(", span.clone())

	for pos in 0..order.length() {
		fi := order[pos]
		prefix := if pos == 0 {
			f"{st.field_names[fi]}: "
		} else {
			f", {st.field_names[fi]}: "
		}
		p_lit := cx.emit_str_lit(prefix, span.clone())
		acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, p_lit, span.clone())

		g_r := cx.hir.add_node(HK_LOCAL_GET, ety, p[0], 0, span.clone())
		fval := cx.hir.add_node(
			HK_FIELD_GET,
			st.field_types[fi],
			g_r,
			fi.to_uint32() or 0,
			span.clone(),
		)
		fstr := emit_nested_to_string(cx, fval, st.field_types[fi], span.clone())
		if fstr != HIR_NONE {
			acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, fstr, span.clone())
		}
	}

	close_p := cx.emit_str_lit(")", span.clone())
	acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, close_p, span.clone())
	return acc
}

export fn emit_to_string(var cx Checker, eh, ety UInt32, move span Span) UInt32 {
	if ety == TY_STRING { return eh }

	if ety == TY_VOID {
		if eh == HIR_NONE or (cx.hir.tag(eh) == HK_BLOCK and cx.hir.rhs(eh) == 0) {
			return cx.emit_str_lit("void", span)
		}

		stmt := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, eh, 0, span.clone())
		lit := cx.emit_str_lit("void", span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, lit, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [stmt, fin], span)
	}

	if is_word_ty(cx, ety) {
		own := cx.lookup_method_fn(ety, "to_string")

		if (
			own != null
			and cx.hir.funcs[own.to_int()].param_types.length() == 1
			and cx.hir.funcs[own.to_int()].ret_type == TY_STRING
		) {
			cx.pending_funcs.append(own)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_STRING, own, cex, span)
		}

		sname := cx.hir.structs[struct_idx(ety)].name.clone()
		if sname == "Decimal" or sname.ends_with("__Decimal") {
			return cx.extern_runtime_call(
				"msstd_decimal_to_string",
				[ety],
				TY_STRING,
				[eh],
				span,
			)
		}
		if sname == "BigInt" or sname.ends_with("__BigInt") {
			return cx.extern_runtime_call(
				"msrt_bigint_to_string",
				[ety],
				TY_STRING,
				[eh],
				span,
			)
		}

		return cx.emit_str_lit(display_type_name(sname), span)
	}

	if ety == TY_UINT64 {
		return emit_int_method(cx, eh, ety, "to_string", [], span)
	}

	if is_int_type(ety) {
		val := if ety == TY_INT {
			eh
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, eh, 0, span.clone())
		}
		return cx.hir.add_node(HK_INT_TO_STR, TY_STRING, val, 0, span)
	}

	if is_float_type(ety) {
		return cx.hir.add_node(HK_FLOAT_TO_STR, TY_STRING, eh, 0, span)
	}

	if is_result_ty(ety) {
		ok_ty := cx.result_ok(ety)
		err_ty := cx.result_err(ety)
		tag_n := cx.hir.tags.length()
		res_id := cx.declare_compiler(f"__rs_{tag_n}", ety, false)
		d_res := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, eh, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
		is_ok := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		var ok_str = HIR_NONE

		if ok_ty == TY_VOID {
			ok_str = cx.emit_str_lit("ok()", span.clone())
		} else {
			g_r1 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
			uok := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
			os := emit_to_string(cx, uok, ok_ty, span.clone())
			op0 := cx.emit_str_lit("ok(", span.clone())
			op1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, op0, os, span.clone())
			op2 := cx.emit_str_lit(")", span.clone())
			ok_str = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, op1, op2, span.clone())
		}

		g_r2 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
		uerr := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		es := emit_to_string(cx, uerr, err_ty, span.clone())
		ep0 := cx.emit_str_lit("error(", span.clone())
		ep1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, ep0, es, span.clone())
		ep2 := cx.emit_str_lit(")", span.clone())
		err_str := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, ep1, ep2, span.clone())
		ie := cx.hir.push_extra(ok_str)
		_e := cx.hir.push_extra(err_str)
		if_n := cx.hir.add_node(HK_IF, TY_STRING, is_ok, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, if_n, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [d_res, fin], span)
	}

	if ety == TY_BOOL {
		t_node := cx.emit_str_lit("true", span.clone())
		f_node := cx.emit_str_lit("false", span.clone())
		iex := cx.hir.push_extra(t_node)
		_f := cx.hir.push_extra(f_node)
		return cx.hir.add_node(HK_IF, TY_STRING, eh, iex, span)
	}

	if is_list_ty(ety) or ety == TY_BYTES {
		// Bytes read as `Bytes(1, 255)`, a list as `[1, 2]`.
		is_bytes := ety == TY_BYTES
		elem_ty := if is_bytes {
			TY_UINT8
		} else {
			cx.list_elem(ety)
		}
		tag_n := cx.hir.tags.length()
		lst_id := cx.declare_compiler(f"__ls_{tag_n}", ety, false)
		acc_id := cx.declare_compiler(f"__la_{tag_n}", TY_STRING, true)
		idx_id := cx.declare_compiler(f"__li_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__ln_{tag_n}", TY_INT, false)
		d_lst := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lst_id, eh, span.clone())
		open_b := cx.emit_str_lit(if is_bytes { "Bytes(" } else { "[" }, span.clone())
		d_acc := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, acc_id, open_b, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_lst0 := cx.hir.add_node(HK_LOCAL_GET, ety, lst_id, 0, span.clone())
		ln_e := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_lst0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_e, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_n0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_n0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
		gt0 := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_i1, z1, span.clone())
		g_acc0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		comma := cx.emit_str_lit(", ", span.clone())
		cat_c := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_acc0, comma, span.clone())
		set_c := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, cat_c, span.clone())
		then_c := cx.emit_block_expr(TY_VOID, [set_c], span.clone())
		ie_c := cx.hir.push_extra(then_c)
		_ec := cx.hir.push_extra(HIR_NONE)
		if_c := cx.hir.add_node(HK_IF, TY_VOID, gt0, ie_c, span.clone())
		g_lst1 := cx.hir.add_node(HK_LOCAL_GET, ety, lst_id, 0, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, elem_ty, g_lst1, g_i2, span.clone())
		el_raw := emit_to_string(cx, el, elem_ty, span.clone())
		var el_s = el_raw

		if elem_ty == TY_STRING {
			es_id := cx.declare_compiler(f"__les_{tag_n}", TY_STRING, false)
			d_es := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, es_id, el_raw, span.clone())
			ges0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, es_id, 0, span.clone())
			is_em := cx.hir.add_node(HK_STR_IS_EMPTY, TY_BOOL, ges0, 0, span.clone())
			qq := cx.emit_str_lit("\"\"", span.clone())
			ges1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, es_id, 0, span.clone())
			qex := cx.hir.push_extra(qq)
			_qe := cx.hir.push_extra(ges1)
			qif := cx.hir.add_node(HK_IF, TY_STRING, is_em, qex, span.clone())
			el_s = cx.emit_block_expr(TY_STRING, [d_es, qif], span.clone())
		}

		g_acc1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		cat_e := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_acc1, el_s, span.clone())
		set_e := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, cat_e, span.clone())
		g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [if_c, set_e, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_acc2 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		close_b := cx.emit_str_lit(if is_bytes { ")" } else { "]" }, span.clone())
		fin := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_acc2, close_b, span.clone())
		fin_st := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, fin, 0, span.clone())
		return cx.emit_block_expr(
			TY_STRING,
			[d_lst, d_acc, d_idx, d_len, wloop, fin_st],
			span,
		)
	}

	if is_nullable_ty(ety) {
		inner := nullable_inner(ety)
		tag_n := cx.hir.tags.length()
		opt_id := cx.declare_compiler(f"__ns_{tag_n}", ety, false)
		d_opt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, opt_id, eh, span.clone())
		g_o0 := cx.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		has_v := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, g_o0, 0, span.clone())
		is_n := cx.hir.add_node(HK_NOT, TY_BOOL, has_v, 0, span.clone())
		null_s := cx.emit_str_lit("null", span.clone())
		g_o1 := cx.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		unw := cx.hir.add_node(HK_NULLABLE_UNWRAP, inner, g_o1, 0, span.clone())
		in_s := emit_to_string(cx, unw, inner, span.clone())
		p0 := cx.emit_str_lit("some(", span.clone())
		p1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, p0, in_s, span.clone())
		p2 := cx.emit_str_lit(")", span.clone())
		some_s := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, p1, p2, span.clone())
		ie := cx.hir.push_extra(null_s)
		_e := cx.hir.push_extra(some_s)
		if_n := cx.hir.add_node(HK_IF, TY_STRING, is_n, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, if_n, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [d_opt, fin], span)
	}

	if is_map_ty(ety) {
		kt := cx.map_key(ety)
		vt := cx.map_val(ety)
		klty := cx.intern_list_ty(kt)
		tag_n := cx.hir.tags.length()
		mp_id := cx.declare_compiler(f"__ms_{tag_n}", ety, false)
		ks_id := cx.declare_compiler(f"__mk_{tag_n}", klty, false)
		acc_id := cx.declare_compiler(f"__ma_{tag_n}", TY_STRING, true)
		idx_id := cx.declare_compiler(f"__mi_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__ml_{tag_n}", TY_INT, false)
		d_mp := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, mp_id, eh, span.clone())
		g_m0 := cx.hir.add_node(HK_LOCAL_GET, ety, mp_id, 0, span.clone())
		keys_h := cx.hir.add_node(HK_MAP_KEYS, klty, g_m0, 0, span.clone())
		d_ks := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, keys_h, span.clone())
		open_s := cx.emit_str_lit("Map(", span.clone())
		d_acc := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, acc_id, open_s, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_k0 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		ln_h := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_k0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_h, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
		gt0 := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_i1, z1, span.clone())
		g_a0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		comma := cx.emit_str_lit(", ", span.clone())
		a_com := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_a0, comma, span.clone())
		s_com := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, a_com, span.clone())
		c_blk := cx.emit_block_expr(TY_VOID, [s_com], span.clone())
		ie := cx.hir.push_extra(c_blk)
		_e := cx.hir.push_extra(HIR_NONE)
		if_com := cx.hir.add_node(HK_IF, TY_VOID, gt0, ie, span.clone())
		g_k1 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		key_v := cx.hir.add_node(HK_LIST_GET, kt, g_k1, g_i2, span.clone())
		k_id := cx.declare_compiler(f"__mkv_{tag_n}", kt, false)
		d_kv := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, key_v, span.clone())
		g_kv0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		ks_s := emit_to_string(cx, g_kv0, kt, span.clone())
		g_m1 := cx.hir.add_node(HK_LOCAL_GET, ety, mp_id, 0, span.clone())
		g_kv1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		got_v := cx.hir.add_node(
			HK_MAP_GET,
			make_nullable_ty(vt),
			g_m1,
			g_kv1,
			span.clone(),
		)
		val_v := if is_nullable_ty(vt) {
			got_v
		} else {
			cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, got_v, 0, span.clone())
		}
		vs_s := emit_to_string(cx, val_v, vt, span.clone())
		g_a1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		p1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_a1, ks_s, span.clone())
		col := cx.emit_str_lit(": ", span.clone())
		p2 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, p1, col, span.clone())
		p3 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, p2, vs_s, span.clone())
		s_acc := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, p3, span.clone())
		g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one, span.clone())
		s_idx := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wb := cx.emit_block_expr(TY_VOID, [if_com, d_kv, s_acc, s_idx], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wb, span.clone())
		g_af := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		cl_s := cx.emit_str_lit(")", span.clone())
		fin_s := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_af, cl_s, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, fin_s, 0, span.clone())
		return cx.emit_block_expr(
			TY_STRING,
			[d_mp, d_ks, d_acc, d_idx, d_len, wloop, fin],
			span,
		)
	}

	if is_set_ty(ety) {
		kt := set_elem(cx, ety)
		klty := cx.intern_list_ty(kt)
		tag_n := cx.hir.tags.length()
		mp_id := cx.declare_compiler(f"__ss_{tag_n}", ety, false)
		ks_id := cx.declare_compiler(f"__sk_{tag_n}", klty, false)
		acc_id := cx.declare_compiler(f"__sa_{tag_n}", TY_STRING, true)
		idx_id := cx.declare_compiler(f"__si_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__sl_{tag_n}", TY_INT, false)
		d_mp := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, mp_id, eh, span.clone())
		g_m0 := cx.hir.add_node(HK_LOCAL_GET, ety, mp_id, 0, span.clone())
		keys_h := cx.hir.add_node(HK_MAP_KEYS, klty, g_m0, 0, span.clone())
		d_ks := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, keys_h, span.clone())
		open_s := cx.emit_str_lit("Set(", span.clone())
		d_acc := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, acc_id, open_s, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_k0 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		ln_h := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_k0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_h, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
		gt0 := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_i1, z1, span.clone())
		g_a0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		comma := cx.emit_str_lit(", ", span.clone())
		a_com := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_a0, comma, span.clone())
		s_com := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, a_com, span.clone())
		c_blk := cx.emit_block_expr(TY_VOID, [s_com], span.clone())
		ie := cx.hir.push_extra(c_blk)
		_e := cx.hir.push_extra(HIR_NONE)
		if_com := cx.hir.add_node(HK_IF, TY_VOID, gt0, ie, span.clone())
		g_k1 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		key_v := cx.hir.add_node(HK_LIST_GET, kt, g_k1, g_i2, span.clone())
		k_id := cx.declare_compiler(f"__skv_{tag_n}", kt, false)
		d_kv := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, key_v, span.clone())
		g_kv := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		ks_str := emit_to_string(cx, g_kv, kt, span.clone())
		g_a1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		a_el := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_a1, ks_str, span.clone())
		s_acc := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, a_el, span.clone())
		g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one, span.clone())
		s_idx := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wb := cx.emit_block_expr(TY_VOID, [if_com, d_kv, s_acc, s_idx], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wb, span.clone())
		g_af := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		cl_s := cx.emit_str_lit(")", span.clone())
		fin_s := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, g_af, cl_s, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, fin_s, 0, span.clone())
		return cx.emit_block_expr(
			TY_STRING,
			[d_mp, d_ks, d_acc, d_idx, d_len, wloop, fin],
			span,
		)
	}

	if is_struct_ty(ety) {
		st := cx.hir.structs[struct_idx(ety).to_int()].clone()
		if st.is_iface {
			return cx.hir.add_node(
				HK_IFACE_TO_STRING,
				TY_STRING,
				eh,
				struct_idx(ety).to_uint32() or 0,
				span,
			)
		}

		mkey := f"{st.name}__to_string"
		mfid := cx.fn_id(mkey)

		// Only a 0-arg `to_string()` that answers a String is the text form.
		if (
			mfid != null
			and cx.hir.funcs[mfid.to_int()].param_types.length() == 1
			and cx.hir.funcs[mfid.to_int()].ret_type == TY_STRING
		) {
			cx.pending_funcs.append(mfid)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_STRING, mfid, cex, span)
		}

		return derived_call(cx, "str", ety, TY_STRING, ["__r"], record_text, [eh], span)
	}

	if is_enum_ty(ety) {
		en := cx.hir.enums[enum_idx(ety)].clone()
		mkey := f"{en.name}__to_string"
		mfid := cx.fn_id(mkey)

		if (
			mfid != null
			and cx.hir.funcs[mfid.to_int()].param_types.length() == 1
			and cx.hir.funcs[mfid.to_int()].ret_type == TY_STRING
		) {
			cx.pending_funcs.append(mfid)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_STRING, mfid, cex, span)
		}

		if en.is_opaque {
			return cx.emit_str_lit(display_type_name(en.name), span)
		}

		return derived_call(cx, "str", ety, TY_STRING, ["__e"], enum_text, [eh], span)
	}

	if is_fn_ty(ety) {
		return cx.emit_str_lit("[function]", span)
	}

	return HIR_NONE
}

// A runtime word (BigInt, Decimal). A C pointer in an `extern type` the program
// declares is not one: it compares, hashes and prints as the record holding its
// address.
export fn is_word_ty(cx Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	st := cx.hir.structs[struct_idx(ty)]
	return st.is_word and not st.is_foreign
}

fn hash_combine(var cx Checker, seed, next UInt32, move span Span) UInt32 {
	return cx.extern_runtime_call(
		"msrt_hash_combine",
		[TY_INT, TY_INT],
		TY_INT,
		[seed, next],
		span,
	)
}

export fn emit_hash(var cx Checker, eh, ety UInt32, move span Span) UInt32 {
	if ety == TY_STRING {
		return cx.extern_runtime_call(
			"msrt_string_hash",
			[TY_STRING],
			TY_INT,
			[eh],
			span,
		)
	}

	if ety == TY_BOOL {
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		zero := cx.emit_int_lit(TY_INT, 0, span.clone())
		iex := cx.hir.push_extra(one)
		_e := cx.hir.push_extra(zero)
		b_int := cx.hir.add_node(HK_IF, TY_INT, eh, iex, span.clone())
		return hash_combine(cx, cx.emit_int_lit(TY_INT, 0, span.clone()), b_int, span)
	}

	if is_int_type(ety) {
		val := if ety == TY_INT {
			eh
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, eh, 0, span.clone())
		}
		return hash_combine(cx, cx.emit_int_lit(TY_INT, 0, span.clone()), val, span)
	}

	if is_word_ty(cx, ety) {
		own := cx.lookup_method_fn(ety, "hash")

		if own != null {
			cx.pending_funcs.append(own)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_INT, own, cex, span)
		}

		s_val := emit_to_string(cx, eh, ety, span.clone())
		return cx.extern_runtime_call(
			"msrt_string_hash",
			[TY_STRING],
			TY_INT,
			[s_val],
			span,
		)
	}

	if is_nullable_ty(ety) {
		inner := nullable_inner(ety)
		tag_n := cx.hir.tags.length()
		opt_id := cx.declare_compiler(f"__ho_{tag_n}", ety, false)
		d_opt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, opt_id, eh, span.clone())
		g_o0 := cx.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		has_v := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, g_o0, 0, span.clone())
		g_o1 := cx.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		unw := cx.hir.add_node(HK_NULLABLE_UNWRAP, inner, g_o1, 0, span.clone())
		ih := emit_hash(cx, unw, inner, span.clone())
		some_h := hash_combine(
			cx,
			cx.emit_int_lit(TY_INT, 1, span.clone()),
			ih,
			span.clone(),
		)
		none_h := cx.emit_int_lit(TY_INT, 0, span.clone())
		iex := cx.hir.push_extra(some_h)
		_e := cx.hir.push_extra(none_h)
		res := cx.hir.add_node(HK_IF, TY_INT, has_v, iex, span.clone())
		return cx.emit_block_expr(TY_INT, [d_opt, res], span)
	}

	if is_struct_ty(ety) {
		own := cx.lookup_method_fn(ety, "hash")

		if own != null {
			cx.pending_funcs.append(own)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_INT, own, cex, span)
		}

		st := cx.hir.structs[struct_idx(ety)].clone()
		tag_n := cx.hir.tags.length()
		rec_id := cx.declare_compiler(f"__hr_{tag_n}", ety, false)
		d_rec := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, rec_id, eh, span.clone())
		var acc = cx.emit_int_lit(TY_INT, 0, span.clone())

		for fi in 0..st.field_types.length() {
			g_r := cx.hir.add_node(HK_LOCAL_GET, ety, rec_id, 0, span.clone())
			fval := cx.hir.add_node(
				HK_FIELD_GET,
				st.field_types[fi],
				g_r,
				fi.to_uint32() or 0,
				span.clone(),
			)
			fh := emit_hash(cx, fval, st.field_types[fi], span.clone())
			acc = hash_combine(cx, acc, fh, span.clone())
		}

		return cx.emit_block_expr(TY_INT, [d_rec, acc], span)
	}

	if is_enum_ty(ety) {
		en := cx.hir.enums[enum_idx(ety)].clone()
		tag_n := cx.hir.tags.length()
		ev_id := cx.declare_compiler(f"__he_{tag_n}", ety, false)
		d_ev := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ev_id, eh, span.clone())
		var acc = cx.emit_int_lit(TY_INT, 0, span.clone())
		var cidx = en.case_field_types.length() - 1

		while cidx >= 0 {
			cfts := en.case_field_types[cidx]
			var ch = cx.emit_int_lit(TY_INT, cidx + 1, span.clone())

			for fi in 0..cfts.length() {
				g_e := cx.hir.add_node(HK_LOCAL_GET, ety, ev_id, 0, span.clone())
				ef := cx.hir.add_node(
					HK_ENUM_FIELD,
					cfts[fi],
					g_e,
					en.case_flat_offsets[cidx] + (
						fi.to_uint32()
						or 0
					),
					span.clone(),
				)
				fh := emit_hash(cx, ef, cfts[fi], span.clone())
				ch = hash_combine(cx, ch, fh, span.clone())
			}

			g_et := cx.hir.add_node(HK_LOCAL_GET, ety, ev_id, 0, span.clone())
			tag_v := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, g_et, 0, span.clone())
			c_lit := cx.emit_int_lit(TY_INT32, cidx, span.clone())
			is_c := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, tag_v, c_lit, span.clone())
			iex := cx.hir.push_extra(ch)
			_e := cx.hir.push_extra(acc)
			acc = cx.hir.add_node(HK_IF, TY_INT, is_c, iex, span.clone())
			cidx -= 1
		}

		return cx.emit_block_expr(TY_INT, [d_ev, acc], span)
	}

	if is_result_ty(ety) {
		ok_ty := cx.result_ok(ety)
		err_ty := cx.result_err(ety)
		tag_n := cx.hir.tags.length()
		res_id := cx.declare_compiler(f"__hs_{tag_n}", ety, false)
		d_res := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, eh, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
		is_ok := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		var ok_h = HIR_NONE

		if ok_ty == TY_VOID {
			ok_h = cx.emit_int_lit(TY_INT, 1, span.clone())
		} else {
			g_r1 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
			uok := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
			ok_h = hash_combine(
				cx,
				cx.emit_int_lit(TY_INT, 1, span.clone()),
				emit_hash(cx, uok, ok_ty, span.clone()),
				span.clone(),
			)
		}

		g_r2 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
		uerr := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		err_h := hash_combine(
			cx,
			cx.emit_int_lit(TY_INT, 2, span.clone()),
			emit_hash(cx, uerr, err_ty, span.clone()),
			span.clone(),
		)
		iex := cx.hir.push_extra(ok_h)
		_e := cx.hir.push_extra(err_h)
		res := cx.hir.add_node(HK_IF, TY_INT, is_ok, iex, span.clone())
		return cx.emit_block_expr(TY_INT, [d_res, res], span)
	}

	return cx.emit_int_lit(TY_INT, 0, span)
}

fn hash_struct_fields(var cx Checker, ety UInt32, p List[UInt32], span Span) UInt32 {
	st := cx.hir.structs[struct_idx(ety)].clone()
	var acc = cx.emit_int_lit(TY_INT, 0, span.clone())

	for fi in 0..st.field_types.length() {
		g_r := cx.hir.add_node(HK_LOCAL_GET, ety, p[0], 0, span.clone())
		fval := cx.hir.add_node(
			HK_FIELD_GET,
			st.field_types[fi],
			g_r,
			fi.to_uint32() or 0,
			span.clone(),
		)
		fh := emit_hash(cx, fval, st.field_types[fi], span.clone())
		acc = hash_combine(cx, acc, fh, span.clone())
	}

	return acc
}

fn hash_enum_cases(var cx Checker, ety UInt32, p List[UInt32], span Span) UInt32 {
	en := cx.hir.enums[enum_idx(ety)].clone()
	var acc = cx.emit_int_lit(TY_INT, 0, span.clone())
	var cidx = en.case_field_types.length() - 1

	while cidx >= 0 {
		cfts := en.case_field_types[cidx]
		var ch = cx.emit_int_lit(TY_INT, cidx + 1, span.clone())

		for fi in 0..cfts.length() {
			g_e := cx.hir.add_node(HK_LOCAL_GET, ety, p[0], 0, span.clone())
			ef := cx.hir.add_node(
				HK_ENUM_FIELD,
				cfts[fi],
				g_e,
				en.case_flat_offsets[cidx] + (fi.to_uint32() or 0),
				span.clone(),
			)
			fh := emit_hash(cx, ef, cfts[fi], span.clone())
			ch = hash_combine(cx, ch, fh, span.clone())
		}

		g_et := cx.hir.add_node(HK_LOCAL_GET, ety, p[0], 0, span.clone())
		tag_v := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, g_et, 0, span.clone())
		c_lit := cx.emit_int_lit(TY_INT32, cidx, span.clone())
		is_c := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, tag_v, c_lit, span.clone())
		iex := cx.hir.push_extra(ch)
		_e := cx.hir.push_extra(acc)
		acc = cx.hir.add_node(HK_IF, TY_INT, is_c, iex, span.clone())
		cidx -= 1
	}

	return acc
}

fn ensure_key_type_hooks(var cx Checker, ty UInt32, var seen Set[UInt32]) Void {
	if seen.contains(ty) { return }

	seen.add(ty)

	if is_nullable_ty(ty) {
		ensure_key_type_hooks(cx, nullable_inner(ty), seen)
		return
	}

	if is_list_ty(ty) {
		ensure_key_type_hooks(cx, cx.list_elem(ty), seen)
		return
	}

	if is_result_ty(ty) {
		ensure_key_type_hooks(cx, cx.result_ok(ty), seen)
		ensure_key_type_hooks(cx, cx.result_err(ty), seen)
		return
	}

	if is_struct_ty(ty) {
		st := cx.hir.structs[struct_idx(ty)].clone()
		if st.is_iface or st.is_opaque or is_word_ty(cx, ty) { return }

		for fty in st.field_types {
			ensure_key_type_hooks(cx, fty, seen)
		}

		sp := Span(0, 0, 0)
		hname := f"{st.name}__hash"
		if cx.fn_id(hname) == null and not cx.method_fns.contains(hname) {
			_hf := derive_fn(
				cx,
				hname,
				ty,
				TY_INT,
				["__k"],
				hash_struct_fields,
				sp.clone(),
			)
		}

		ename := f"{st.name}__equals"
		if cx.fn_id(ename) == null and not cx.method_fns.contains(ename) {
			_ef := derive_fn(cx, ename, ty, TY_BOOL, ["__a", "__b"], equal_fields, sp)
		}
		return
	}

	if is_enum_ty(ty) {
		en := cx.hir.enums[enum_idx(ty)].clone()
		if en.is_opaque { return }

		for cfts in en.case_field_types {
			for fty in cfts {
				ensure_key_type_hooks(cx, fty, seen)
			}
		}

		sp := Span(0, 0, 0)
		hname := f"{en.name}__hash"
		if cx.fn_id(hname) == null and not cx.method_fns.contains(hname) {
			_hf := derive_fn(
				cx,
				hname,
				ty,
				TY_INT,
				["__k"],
				hash_enum_cases,
				sp.clone(),
			)
		}

		if not en.flat_field_types.is_empty() {
			ename := f"{en.name}__equals"
			if cx.fn_id(ename) == null and not cx.method_fns.contains(ename) {
				_ef := derive_fn(
					cx,
					ename,
					ty,
					TY_BOOL,
					["__a", "__b"],
					equal_enum_cases,
					sp,
				)
			}
		}
	}
}

export fn synthesize_map_key_hooks(var cx Checker) Void {
	var seen = Set[UInt32]()
	keys := cx.hir.map_keys.clone()
	for kty in keys {
		ensure_key_type_hooks(cx, kty, seen)
	}
}
