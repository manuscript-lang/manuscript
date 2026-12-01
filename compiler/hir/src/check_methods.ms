// Built-in method emitters, structural equality, to_string, and binary operators.
import (
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BOOL_LIT,
	HK_BYTES_DECODE_UTF8,
	HK_BYTES_INDEX_OF_BYTE,
	HK_BYTES_VIEW,
	HK_CALL,
	HK_CAST,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_DIV_CHECKED,
	HK_ENUM_TAG,
	HK_EXPR_STMT,
	HK_FIELD_GET,
	HK_FLOAT_LIT,
	HK_FLOAT_TO_STR,
	HK_IF,
	HK_INDIRECT_CALL,
	HK_INT_LIT,
	HK_INT_TO_STR,
	HK_INT_TO_U32,
	HK_IS_NOT_NULL,
	HK_LIST_APPEND,
	HK_LIST_CLEAR,
	HK_LIST_CLONE,
	HK_LIST_EXTEND,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_JOIN,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_POP,
	HK_LIST_REMOVE,
	HK_LIST_REPEAT,
	HK_LIST_SET,
	HK_LIST_SORT,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_CLEAR,
	HK_MAP_CLONE,
	HK_MAP_CONTAINS,
	HK_MAP_ENTRIES,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_LEN,
	HK_MAP_REMOVE,
	HK_MAP_SET,
	HK_MAP_VALUES,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_OR,
	HK_PROMISE_WAIT,
	HK_RES_IS_OK,
	HK_RES_UNWRAP_ERR,
	HK_RES_UNWRAP_OK,
	HK_STR_CLONE,
	HK_STR_CONCAT,
	HK_STR_CONTAINS,
	HK_STR_ENDS_WITH,
	HK_STR_EQ,
	HK_STR_INDEX_OF,
	HK_STR_IS_EMPTY,
	HK_STR_LAST_INDEX_OF,
	HK_STR_LEN,
	HK_STR_LINES,
	HK_STR_LIT,
	HK_STR_LOWER,
	HK_STR_PARSE_INT,
	HK_STR_REPEAT,
	HK_STR_REPLACE,
	HK_STR_SCALAR_AT,
	HK_STR_SCALAR_LEN,
	HK_STR_SLICE,
	HK_STR_SPLIT,
	HK_STR_STARTS_WITH,
	HK_STR_TRIM,
	HK_STR_VIEW_BYTES,
	HK_SUB_CHECKED,
	HK_WHILE,
	HirStruct,
	PURITY_PARTIAL from "./hir.ms",
	TY_BOOL,
	TY_BYTES,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_NULL,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT16,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	is_enum_ty,
	is_float_type,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_struct_ty,
	make_nullable_ty,
	make_result_ty,
	map_idx,
	nullable_inner,
	result_ok,
	struct_idx,
	type_display from "./types.ms",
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
	BOP_SUB from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

export fn emit_equal(var cx Checker, lhs, rhs, ty UInt32, move span Span) UInt32 {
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
		a_id := cx.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_local(f"__eqb_{tag_n}", ty, false)
		len_id := cx.declare_local(f"__eqn_{tag_n}", TY_INT, false)
		idx_id := cx.declare_local(f"__eqi_{tag_n}", TY_INT, true)
		ok_id := cx.declare_local(f"__eqr_{tag_n}", TY_BOOL, true)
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
		a_id := cx.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_local(f"__eqb_{tag_n}", ty, false)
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
		st := cx.hir.structs[struct_idx(ty)].clone()
		if st.field_names.is_empty() {
			return cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span)
		}

		tag_n := cx.hir.tags.length()
		a_id := cx.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_local(f"__eqb_{tag_n}", ty, false)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		var acc = HIR_NONE

		for fi in 0..st.field_names.length() {
			fty := st.field_types[fi]
			ga := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
			gb := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
			fa := cx.hir.add_node(
				HK_FIELD_GET,
				fty,
				ga,
				fi.to_uint32() or 0,
				span.clone(),
			)
			fb := cx.hir.add_node(
				HK_FIELD_GET,
				fty,
				gb,
				fi.to_uint32() or 0,
				span.clone(),
			)
			feq := emit_equal(cx, fa, fb, fty, span.clone())
			acc = if acc == HIR_NONE {
				feq
			} else {
				cx.hir.add_node(HK_AND, TY_BOOL, acc, feq, span.clone())
			}
		}

		return cx.emit_block_expr(TY_BOOL, [d_a, d_b, acc], span)
	}

	if is_enum_ty(ty) {
		ta := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, lhs, 0, span.clone())
		tb := cx.hir.add_node(HK_ENUM_TAG, TY_INT32, rhs, 0, span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ta, tb, span)
	}

	if is_result_ty(ty) {
		ok_ty := result_ok(ty)
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_local(f"__eqb_{tag_n}", ty, false)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		oa := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, ga0, 0, span.clone())
		ob := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, gb0, 0, span.clone())
		both := cx.hir.add_node(HK_AND, TY_BOOL, oa, ob, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ua := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, ga1, 0, span.clone())
		ub := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, gb1, 0, span.clone())
		eq_ok := if ok_ty == TY_VOID {
			cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		} else {
			emit_equal(cx, ua, ub, ok_ty, span.clone())
		}
		f_lit := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		iex := cx.hir.push_extra(eq_ok)
		_e := cx.hir.push_extra(f_lit)
		res := cx.hir.add_node(HK_IF, TY_BOOL, both, iex, span.clone())
		return cx.emit_block_expr(TY_BOOL, [d_a, d_b, res], span)
	}

	return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, lhs, rhs, span)
}

export fn emit_to_string(var cx Checker, eh, ety UInt32, move span Span) UInt32 {
	if ety == TY_STRING { return eh }

	if is_int_type(ety) {
		val := if ety == TY_INT {
			eh
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, eh, 0, span.clone())
		}
		return cx.hir.add_node(HK_INT_TO_STR, TY_STRING, val, 0, span)
	}

	if is_float_type(ety) {
		val := if ety == TY_FLOAT64 {
			eh
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, eh, 0, span.clone())
		}
		return cx.hir.add_node(HK_FLOAT_TO_STR, TY_STRING, val, 0, span)
	}

	if ety == TY_BOOL {
		t_node := cx.emit_str_lit("true", span.clone())
		f_node := cx.emit_str_lit("false", span.clone())
		iex := cx.hir.push_extra(t_node)
		_f := cx.hir.push_extra(f_node)
		return cx.hir.add_node(HK_IF, TY_STRING, eh, iex, span)
	}

	if is_list_ty(ety) {
		elem_ty := cx.list_elem(ety)
		tag_n := cx.hir.tags.length()
		lst_id := cx.declare_local(f"__ls_{tag_n}", ety, false)
		acc_id := cx.declare_local(f"__la_{tag_n}", TY_STRING, true)
		idx_id := cx.declare_local(f"__li_{tag_n}", TY_INT, true)
		len_id := cx.declare_local(f"__ln_{tag_n}", TY_INT, false)
		d_lst := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lst_id, eh, span.clone())
		open_b := cx.emit_str_lit("[", span.clone())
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
		el_s := emit_to_string(cx, el, elem_ty, span.clone())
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
		close_b := cx.emit_str_lit("]", span.clone())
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
		opt_id := cx.declare_local(f"__ns_{tag_n}", ety, false)
		d_opt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, opt_id, eh, span.clone())
		g_o0 := cx.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		nlit := cx.hir.add_node(HK_NULL, ety, 0, 0, span.clone())
		is_n := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, g_o0, nlit, span.clone())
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

	if is_struct_ty(ety) {
		st := cx.hir.structs[struct_idx(ety).to_int()].clone()
		mkey := f"{st.name}.to_string"
		mfid := cx.fn_index.get(mkey)

		if mfid != null {
			cx.pending_funcs.append(mfid)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_STRING, mfid, cex, span)
		}

		// Default structural record formatting: TypeName(f0: v0, f1: v1)
		tag_n := cx.hir.tags.length()
		rec_id := cx.declare_local(f"__rs_{tag_n}", ety, false)
		d_rec := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, rec_id, eh, span.clone())
		var disp_name = st.name.clone()

		if disp_name.starts_with("m") {
			sep := disp_name.index_of("__")
			if sep != null {
				disp_name = disp_name.slice(sep + 2, disp_name.length())
			}
		}

		var acc = cx.emit_str_lit(f"{disp_name}(", span.clone())

		for fi in 0..st.field_names.length() {
			prefix := if fi == 0 {
				f"{st.field_names[fi]}: "
			} else {
				f", {st.field_names[fi]}: "
			}
			p_lit := cx.emit_str_lit(prefix, span.clone())
			acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, p_lit, span.clone())

			g_r := cx.hir.add_node(HK_LOCAL_GET, ety, rec_id, 0, span.clone())
			fval := cx.hir.add_node(
				HK_FIELD_GET,
				st.field_types[fi],
				g_r,
				fi.to_uint32() or 0,
				span.clone(),
			)
			fstr := emit_to_string(cx, fval, st.field_types[fi], span.clone())
			if fstr != HIR_NONE {
				acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, fstr, span.clone())
			}
		}

		close_p := cx.emit_str_lit(")", span.clone())
		acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, close_p, span.clone())

		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, acc, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [d_rec, fin], span)
	}

	return HIR_NONE
}

fn emit_list_slice_copy(
	var cx Checker,
	recv_val,
	rty,
	start_h,
	end_h UInt32,
	move span Span,
) UInt32 {
	ety := cx.list_elem(rty)
	tag_n := cx.hir.tags.length()
	src_id := cx.declare_local(f"__sl_s_{tag_n}", rty, false)
	out_id := cx.declare_local(f"__sl_o_{tag_n}", rty, true)
	idx_id := cx.declare_local(f"__sl_i_{tag_n}", TY_INT, true)
	end_id := cx.declare_local(f"__sl_e_{tag_n}", TY_INT, false)
	d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
	lex := cx.hir.push_extra(0)
	empty_l := cx.hir.add_node(HK_LIST_LIT, rty, lex, 0, span.clone())
	d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
	d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, start_h, span.clone())
	d_end := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, end_h, span.clone())
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	g_e0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
	cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_e0, span.clone())
	g_src := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	el := cx.hir.add_node(HK_LIST_GET, ety, g_src, g_i1, span.clone())
	out_ptr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
	app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, out_ptr, el, span.clone())
	g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	one := cx.emit_int_lit(TY_INT, 1, span.clone())
	inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
	set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
	wbody := cx.emit_block_expr(TY_VOID, [app, set_i], span.clone())
	wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
	g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	fin := cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
	return cx.emit_block_expr(rty, [d_src, d_out, d_idx, d_end, wloop, fin], span)
}

fn emit_clamp_index(var cx Checker, n_h, len_h UInt32, move span Span) UInt32 {
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	lt0 := cx.hir.add_node(HK_CMP_LT, TY_BOOL, n_h, z0, span.clone())
	gtl := cx.hir.add_node(HK_CMP_GT, TY_BOOL, n_h, len_h, span.clone())
	ie2 := cx.hir.push_extra(len_h)
	_e2 := cx.hir.push_extra(n_h)
	inner := cx.hir.add_node(HK_IF, TY_INT, gtl, ie2, span.clone())
	ie1 := cx.hir.push_extra(z0)
	_e1 := cx.hir.push_extra(inner)
	return cx.hir.add_node(HK_IF, TY_INT, lt0, ie1, span)
}

fn emit_list_sort_body(
	var cx Checker,
	out_id,
	rty,
	cmp_h UInt32,
	move span Span,
) List[UInt32] {
	ety := cx.list_elem(rty)
	tag_n := cx.hir.tags.length()
	cmp_id := cx.declare_local(f"__sc_{tag_n}", cx.hir.ty(cmp_h), false)
	len_id := cx.declare_local(f"__sn_{tag_n}", TY_INT, false)
	i_id := cx.declare_local(f"__si_{tag_n}", TY_INT, true)
	j_id := cx.declare_local(f"__sj_{tag_n}", TY_INT, true)
	key_id := cx.declare_local(f"__sk_{tag_n}", ety, false)
	d_cmp := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, cmp_id, cmp_h, span.clone())
	g_o0 := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	ln_e := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_o0, 0, span.clone())
	d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_e, span.clone())
	one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
	d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, one0, span.clone())
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	g_n0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	outer_cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_n0, span.clone())
	g_o1 := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	key_e := cx.hir.add_node(HK_LIST_GET, ety, g_o1, g_i1, span.clone())
	d_key := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, key_id, key_e, span.clone())
	g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	one1 := cx.emit_int_lit(TY_INT, 1, span.clone())
	j_init := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i2, one1, span.clone())
	d_j := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, j_id, j_init, span.clone())
	g_j0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	j_ge0 := cx.hir.add_node(HK_CMP_GE, TY_BOOL, g_j0, z0, span.clone())
	g_o2 := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	g_j1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	oj := cx.hir.add_node(HK_LIST_GET, ety, g_o2, g_j1, span.clone())
	g_key0 := cx.hir.add_node(HK_LOCAL_GET, ety, key_id, 0, span.clone())
	g_cmp := cx.hir.add_node(HK_LOCAL_GET, cx.hir.ty(cmp_h), cmp_id, 0, span.clone())
	cex := cx.hir.push_extra(2)
	_a0 := cx.hir.push_extra(oj)
	_a1 := cx.hir.push_extra(g_key0)
	cmp_res := cx.hir.add_node(HK_INDIRECT_CALL, TY_INT, g_cmp, cex, span.clone())
	z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
	cmp_gt0 := cx.hir.add_node(HK_CMP_GT, TY_BOOL, cmp_res, z1, span.clone())
	inner_cond := cx.hir.add_node(HK_AND, TY_BOOL, j_ge0, cmp_gt0, span.clone())
	g_j2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one2 := cx.emit_int_lit(TY_INT, 1, span.clone())
	jp1 := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_j2, one2, span.clone())
	g_o3 := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	g_j3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	oj2 := cx.hir.add_node(HK_LIST_GET, ety, g_o3, g_j3, span.clone())
	optr0 := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
	sex0 := cx.hir.push_extra(jp1)
	_sv0 := cx.hir.push_extra(oj2)
	set_shift := cx.hir.add_node(HK_LIST_SET, TY_VOID, optr0, sex0, span.clone())
	g_j4 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one3 := cx.emit_int_lit(TY_INT, 1, span.clone())
	jm1 := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_j4, one3, span.clone())
	set_j := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, j_id, jm1, span.clone())
	ibody := cx.emit_block_expr(TY_VOID, [set_shift, set_j], span.clone())
	iloop := cx.hir.add_node(HK_WHILE, TY_VOID, inner_cond, ibody, span.clone())
	g_j5 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one4 := cx.emit_int_lit(TY_INT, 1, span.clone())
	jp1_f := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_j5, one4, span.clone())
	g_key1 := cx.hir.add_node(HK_LOCAL_GET, ety, key_id, 0, span.clone())
	optr1 := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
	sex1 := cx.hir.push_extra(jp1_f)
	_sv1 := cx.hir.push_extra(g_key1)
	set_key := cx.hir.add_node(HK_LIST_SET, TY_VOID, optr1, sex1, span.clone())
	g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	one5 := cx.emit_int_lit(TY_INT, 1, span.clone())
	ip1 := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one5, span.clone())
	set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, i_id, ip1, span.clone())
	obody := cx.emit_block_expr(
		TY_VOID,
		[d_key, d_j, iloop, set_key, set_i],
		span.clone(),
	)
	oloop := cx.hir.add_node(HK_WHILE, TY_VOID, outer_cond, obody, span)
	return [d_cmp, d_len, d_i, oloop]
}

export fn is_builtin_method(rty UInt32, mname String, argc Int) Bool {
	if rty == TY_STRING {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "clone"
			or mname == "upper"
			or mname == "lower"
			or mname == "reverse"
			or mname == "scalar_length"
			or mname == "trim_start"
			or mname == "trim_end"
			or mname == "quote"
			or mname == "chars"
			or mname == "lines"
			or mname == "fields"
			or mname == "scalar_values"
			or mname == "view_bytes"
			or mname == "to_bytes"
			or mname == "as_bytes"
			or mname == "parse_int"
			or mname == "trim"
		) {
			return true
		}
		if (
			(
				mname == "compare"
				or mname == "repeat"
				or mname == "contains"
				or mname == "starts_with"
				or mname == "ends_with"
				or mname == "split"
				or mname == "last_index_of"
				or mname == "repeated"
				or mname == "index_of"
				or mname == "concat"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(
				mname == "replace_first"
				or mname == "slice"
				or mname == "view"
				or mname == "replace"
			)
			and argc == 2
		) {
			return true
		}
		if (
			(
				mname == "scalar_at"
				or mname == "pad_start"
				or mname == "pad_end"
			)
			and argc >= 1
		) {
			return true
		}

		return false
	}

	if rty == TY_BYTES {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "decode_utf8"
			or mname == "into_string"
		) {
			return true
		}
		if (
			(
				mname == "build"
				or mname == "drain"
				or mname == "drain_string"
				or mname == "to_list"
				or mname == "clear"
			)
			and argc == 0
		) {
			return true
		}
		if (
			(
				mname == "get"
				or mname == "concat"
				or mname == "append"
				or mname == "append_bytes"
				or mname == "append_string"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(
				mname == "decode_utf8_range"
				or mname == "get_or"
				or mname == "view"
				or mname == "slice"
			)
			and argc == 2
		) {
			return true
		}
		if mname == "index_of_byte" and argc >= 1 { return true }

		return false
	}

	if is_list_ty(rty) {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "to_string"
			or mname == "clone"
			or mname == "first"
			or mname == "last"
			or mname == "reversed"
			or mname == "clear"
			or mname == "pop"
		) {
			return true
		}
		if (mname == "sorted" or mname == "sort") and (argc == 0 or argc == 1) {
			return true
		}
		if (
			(
				mname == "take"
				or mname == "drop"
				or mname == "concat"
				or mname == "contains"
				or mname == "repeated"
				or mname == "join"
				or mname == "get"
				or mname == "append"
				or mname == "append_all"
				or mname == "extend"
				or mname == "remove"
			)
			and argc == 1
		) {
			return true
		}
		if mname == "set" and argc == 2 { return true }

		return false
	}

	if is_map_ty(rty) {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "clone"
			or mname == "keys"
			or mname == "values"
			or mname == "entries"
			or mname == "clear"
		) {
			return true
		}
		if (mname == "get" or mname == "contains" or mname == "remove") and argc == 1 {
			return true
		}
		if (
			(
				mname == "get_or"
				or mname == "add"
				or mname == "set"
				or mname == "add_default"
			)
			and argc == 2
		) {
			return true
		}

		return false
	}

	if is_int_type(rty) {
		if (
			mname == "to_int"
			or mname == "to_int64"
			or mname == "to_int8"
			or mname == "to_int16"
			or mname == "to_int32"
			or mname == "to_uint8"
			or mname == "to_uint16"
			or mname == "to_uint32"
			or mname == "to_uint64"
			or mname == "to_float"
			or mname == "to_float32"
			or mname == "to_string"
			or mname == "to_hex"
			or mname == "abs"
			or mname == "sign"
		) {
			return true
		}
		if mname == "compare" and argc == 1 { return true }

		return false
	}

	if is_float_type(rty) {
		if (
			mname == "to_string"
			or mname == "truncate_to_int"
			or mname == "to_int"
			or mname == "to_float"
			or mname == "to_float32"
			or mname == "abs"
			or mname == "sign"
			or mname == "is_nan"
			or mname == "is_finite"
			or mname == "is_infinite"
			or mname == "floor"
			or mname == "ceil"
			or mname == "round"
			or mname == "trunc"
			or mname == "sqrt"
		) {
			return true
		}
		if mname == "compare" and argc == 1 { return true }

		return false
	}

	if rty == TY_BOOL and mname == "to_string" { return true }

	if is_result_ty(rty) {
		if mname == "is_ok" or mname == "is_error" or mname == "get" or mname == "err" {
			return true
		}
		if mname == "get_or" and argc == 1 { return true }

		return false
	}

	if is_promise_ty(rty) and mname == "wait" { return true }

	return false
}

export fn needs_lvalue_ptr(rty UInt32, mname String) Bool {
	if rty == TY_BYTES {
		return (
			mname == "append"
			or mname == "append_bytes"
			or mname == "append_string"
			or mname == "clear"
		)
	}
	if is_list_ty(rty) {
		return (
			mname == "append"
			or mname == "append_all"
			or mname == "extend"
			or mname == "clear"
			or mname == "pop"
			or mname == "sort"
			or mname == "remove"
			or mname == "set"
		)
	}
	if is_map_ty(rty) {
		return (
			mname == "add"
			or mname == "set"
			or mname == "add_default"
			or mname == "clear"
			or mname == "remove"
		)
	}

	return false
}

export fn emit_str_method(
	var cx Checker,
	recv_val UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	argc := args.length()
	if mname == "length" {
		return cx.hir.add_node(HK_STR_LEN, TY_INT, recv_val, 0, span)
	}
	if mname == "is_empty" {
		return cx.hir.add_node(HK_STR_IS_EMPTY, TY_BOOL, recv_val, 0, span)
	}
	if mname == "clone" {
		return cx.hir.add_node(HK_STR_CLONE, TY_STRING, recv_val, 0, span)
	}
	if mname == "upper" {
		return cx.extern_runtime_call(
			"msrt_string_upper",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "lower" {
		return cx.extern_runtime_call(
			"msrt_string_lower",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "reverse" {
		return cx.extern_runtime_call(
			"msrt_string_reverse",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "scalar_length" {
		return cx.extern_runtime_call(
			"msrt_string_scalar_length",
			[TY_STRING],
			TY_INT,
			[recv_val],
			span,
		)
	}
	if mname == "trim_start" {
		return cx.extern_runtime_call(
			"msrt_string_trim_start",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "trim_end" {
		return cx.extern_runtime_call(
			"msrt_string_trim_end",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "quote" {
		return cx.extern_runtime_call(
			"msrt_string_quote",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "chars" {
		return cx.extern_runtime_call(
			"msrt_string_chars",
			[TY_STRING],
			cx.intern_list_ty(TY_STRING),
			[recv_val],
			span,
		)
	}
	if mname == "lines" {
		return cx.extern_runtime_call(
			"msrt_string_lines",
			[TY_STRING],
			cx.intern_list_ty(TY_STRING),
			[recv_val],
			span,
		)
	}
	if mname == "fields" {
		return cx.extern_runtime_call(
			"msrt_string_fields",
			[TY_STRING],
			cx.intern_list_ty(TY_STRING),
			[recv_val],
			span,
		)
	}
	if mname == "scalar_values" {
		return cx.extern_runtime_call(
			"msrt_string_scalar_values",
			[TY_STRING],
			cx.intern_list_ty(TY_INT),
			[recv_val],
			span,
		)
	}

	if mname == "compare" and argc == 1 {
		other := args[0]
		return cx.extern_runtime_call(
			"msrt_string_compare",
			[TY_STRING, TY_STRING],
			TY_INT,
			[recv_val, other],
			span,
		)
	}

	if mname == "repeat" and argc == 1 {
		cnt := args[0]
		return cx.extern_runtime_call(
			"msrt_string_repeat",
			[TY_STRING, TY_INT],
			TY_STRING,
			[recv_val, cnt],
			span,
		)
	}

	if mname == "replace_first" and argc == 2 {
		a0 := args[0]
		a1 := args[1]
		return cx.extern_runtime_call(
			"msrt_string_replace_first",
			[TY_STRING, TY_STRING, TY_STRING],
			TY_STRING,
			[recv_val, a0, a1],
			span,
		)
	}

	if (
		(mname == "contains" or mname == "starts_with" or mname == "ends_with")
		and argc == 1
	) {
		a0 := args[0]
		hk := if mname == "contains" {
			HK_STR_CONTAINS
		} else if mname == "starts_with" {
			HK_STR_STARTS_WITH
		} else {
			HK_STR_ENDS_WITH
		}
		return cx.hir.add_node(hk, TY_BOOL, recv_val, a0, span)
	}

	if mname == "slice" and argc == 2 {
		a0 := args[0]
		a1 := args[1]
		hex := cx.hir.push_extra(a0)
		_e := cx.hir.push_extra(a1)
		return cx.hir.add_node(HK_STR_SLICE, TY_STRING, recv_val, hex, span)
	}

	if mname == "view_bytes" or mname == "to_bytes" or mname == "as_bytes" {
		return cx.hir.add_node(HK_STR_VIEW_BYTES, TY_BYTES, recv_val, 0, span)
	}

	if mname == "lines" {
		lt := cx.intern_list_ty(TY_STRING)
		return cx.hir.add_node(HK_STR_LINES, lt, recv_val, 0, span)
	}

	if mname == "scalar_at" and argc >= 1 {
		off_h := args[0]
		var def_h = HIR_NONE

		if argc >= 2 {
			def_h = args[1]
		} else {
			z_idx := cx.hir.add_int(-1)
			def_h = cx.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		}

		hex := cx.hir.push_extra(off_h)
		_d := cx.hir.push_extra(def_h)
		return cx.hir.add_node(HK_STR_SCALAR_AT, TY_INT, recv_val, hex, span)
	}

	if mname == "parse_int" {
		return cx.hir.add_node(
			HK_STR_PARSE_INT,
			make_nullable_ty(TY_INT),
			recv_val,
			0,
			span,
		)
	}
	if mname == "trim" {
		return cx.hir.add_node(HK_STR_TRIM, TY_STRING, recv_val, 0, span)
	}

	if mname == "view" {
		if argc == 2 {
			a0 := args[0]
			a1 := args[1]
			hex := cx.hir.push_extra(a0)
			_e := cx.hir.push_extra(a1)
			return cx.hir.add_node(HK_STR_SLICE, TY_STRING, recv_val, hex, span)
		}

		return recv_val
	}

	if mname == "split" and argc == 1 {
		sep_h := args[0]
		lt := cx.intern_list_ty(TY_STRING)
		return cx.hir.add_node(HK_STR_SPLIT, lt, recv_val, sep_h, span)
	}

	if mname == "replace" and argc == 2 {
		a0 := args[0]
		a1 := args[1]
		hex := cx.hir.push_extra(a0)
		_e := cx.hir.push_extra(a1)
		return cx.hir.add_node(HK_STR_REPLACE, TY_STRING, recv_val, hex, span)
	}

	if mname == "last_index_of" and argc == 1 {
		needle_h := args[0]
		return cx.hir.add_node(
			HK_STR_LAST_INDEX_OF,
			make_nullable_ty(TY_INT),
			recv_val,
			needle_h,
			span,
		)
	}

	if mname == "repeated" and argc == 1 {
		cnt_h := args[0]
		return cx.hir.add_node(HK_STR_REPEAT, TY_STRING, recv_val, cnt_h, span)
	}

	if mname == "scalar_length" {
		return cx.hir.add_node(HK_STR_SCALAR_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "index_of" and argc == 1 {
		needle_h := args[0]
		return cx.hir.add_node(
			HK_STR_INDEX_OF,
			make_nullable_ty(TY_INT),
			recv_val,
			needle_h,
			span,
		)
	}

	if mname == "lower" {
		return cx.hir.add_node(HK_STR_LOWER, TY_STRING, recv_val, 0, span)
	}

	if mname == "concat" and argc == 1 {
		other_h := args[0]
		return cx.hir.add_node(HK_STR_CONCAT, TY_STRING, recv_val, other_h, span)
	}

	if (mname == "pad_start" or mname == "pad_end") and argc >= 1 {
		tgt_h := args[0]
		fill_h := if argc >= 2 {
			args[1]
		} else {
			cx.emit_str_lit(" ", span.clone())
		}
		tag_n := cx.hir.tags.length()
		s_id := cx.declare_local(f"__ps_{tag_n}", TY_STRING, false)
		n_id := cx.declare_local(f"__pn_{tag_n}", TY_INT, false)
		d_s := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, s_id, recv_val, span.clone())
		gs0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		slen := cx.hir.add_node(HK_STR_SCALAR_LEN, TY_INT, gs0, 0, span.clone())
		need := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, tgt_h, slen, span.clone())
		d_n := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, n_id, need, span.clone())
		gn0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, n_id, 0, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		gt0 := cx.hir.add_node(HK_CMP_GT, TY_BOOL, gn0, z0, span.clone())
		gn1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, n_id, 0, span.clone())
		pad_s := cx.hir.add_node(HK_STR_REPEAT, TY_STRING, fill_h, gn1, span.clone())
		gs1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		padded := if mname == "pad_start" {
			cx.hir.add_node(HK_STR_CONCAT, TY_STRING, pad_s, gs1, span.clone())
		} else {
			cx.hir.add_node(HK_STR_CONCAT, TY_STRING, gs1, pad_s, span.clone())
		}
		gs2 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		iex := cx.hir.push_extra(padded)
		_e := cx.hir.push_extra(gs2)
		res := cx.hir.add_node(HK_IF, TY_STRING, gt0, iex, span.clone())
		return cx.emit_block_expr(TY_STRING, [d_s, d_n, res], span)
	}

	return HIR_NONE
}

export fn emit_bytes_method(
	var cx Checker,
	recv_val,
	ptr_h UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	if mname == "length" {
		return cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		z_idx := cx.hir.add_int(0)
		z := cx.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "decode_utf8" or mname == "into_string" {
		return cx.hir.add_node(
			HK_BYTES_DECODE_UTF8,
			make_nullable_ty(TY_STRING),
			recv_val,
			0,
			span,
		)
	}

	argc := args.length()

	if mname == "decode_utf8_range" and argc == 2 {
		st_h := args[0]
		en_h := args[1]
		hex := cx.hir.push_extra(st_h)
		_e := cx.hir.push_extra(en_h)
		vw := cx.hir.add_node(HK_BYTES_VIEW, TY_BYTES, recv_val, hex, span.clone())
		return cx.hir.add_node(
			HK_BYTES_DECODE_UTF8,
			make_nullable_ty(TY_STRING),
			vw,
			0,
			span,
		)
	}

	if mname == "get" and argc == 1 {
		idx_h := args[0]
		return cx.hir.add_node(HK_LIST_GET, TY_UINT8, recv_val, idx_h, span)
	}

	if mname == "get_or" and argc == 2 {
		idx_h := args[0]
		def_h := coerce_expr(cx, args[1], TY_UINT8, span.clone())
		opt_h := cx.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(TY_UINT8),
			recv_val,
			idx_h,
			span.clone(),
		)
		return cx.hir.add_node(HK_NULLABLE_OR, TY_UINT8, opt_h, def_h, span)
	}

	if mname == "index_of_byte" and argc >= 1 {
		val_h := args[0]
		var st_h = HIR_NONE

		if argc >= 2 {
			st_h = args[1]
		} else {
			z_idx := cx.hir.add_int(0)
			st_h = cx.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		}

		hex := cx.hir.push_extra(val_h)
		_s := cx.hir.push_extra(st_h)
		return cx.hir.add_node(
			HK_BYTES_INDEX_OF_BYTE,
			make_nullable_ty(TY_INT),
			recv_val,
			hex,
			span,
		)
	}

	if (mname == "view" or mname == "slice") and argc == 2 {
		st_h := args[0]
		en_h := args[1]
		hex := cx.hir.push_extra(st_h)
		_e := cx.hir.push_extra(en_h)
		return cx.hir.add_node(HK_BYTES_VIEW, TY_BYTES, recv_val, hex, span)
	}

	if (mname == "build" or mname == "drain") and argc == 0 {
		return recv_val
	}
	if mname == "drain_string" and argc == 0 {
		return cx.hir.add_node(
			HK_BYTES_DECODE_UTF8,
			make_nullable_ty(TY_STRING),
			recv_val,
			0,
			span,
		)
	}

	if mname == "concat" and argc == 1 {
		other_h := args[0]
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_local(f"__bc_{tag_n}", TY_BYTES, true)
		cl := cx.hir.add_node(HK_LIST_CLONE, TY_BYTES, recv_val, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, cl, span.clone())
		p_out := cx.hir.add_node(HK_LOCAL_ADDR, TY_BYTES, out_id, 0, span.clone())
		ext := cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, p_out, other_h, span.clone())
		g_out := cx.hir.add_node(HK_LOCAL_GET, TY_BYTES, out_id, 0, span.clone())
		return cx.emit_block_expr(TY_BYTES, [d_out, ext, g_out], span)
	}

	if mname == "to_list" and argc == 0 {
		lty := cx.intern_list_ty(TY_UINT8)
		return cx.hir.add_node(HK_LIST_CLONE, lty, recv_val, 0, span)
	}

	if (
		mname == "append"
		or mname == "append_bytes"
		or mname == "append_string"
		or mname == "clear"
	) {
		if ptr_h == HIR_NONE { return HIR_NONE }

		if mname == "append" and argc == 1 {
			val_h := coerce_expr(cx, args[0], TY_UINT8, span.clone())
			return cx.hir.add_node(HK_LIST_APPEND, TY_VOID, ptr_h, val_h, span)
		}

		if mname == "append_bytes" and argc == 1 {
			other_h := args[0]
			return cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, ptr_h, other_h, span)
		}

		if mname == "append_string" and argc == 1 {
			s_h := args[0]
			vb := cx.hir.add_node(HK_STR_VIEW_BYTES, TY_BYTES, s_h, 0, span.clone())
			return cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, ptr_h, vb, span)
		}

		if mname == "clear" and argc == 0 {
			return cx.hir.add_node(HK_LIST_CLEAR, TY_VOID, ptr_h, 0, span)
		}
	}

	return HIR_NONE
}

export fn emit_list_method(
	var cx Checker,
	recv_val,
	ptr_h,
	recv_local,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	if mname == "length" {
		return cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		z := cx.emit_int_lit(TY_INT, 0, span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "to_string" {
		return emit_to_string(cx, recv_val, rty, span)
	}
	if mname == "clone" {
		return cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span)
	}

	if mname == "first" {
		ety := cx.list_elem(rty)
		z := cx.emit_int_lit(TY_INT, 0, span.clone())
		return cx.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			z,
			span,
		)
	}

	if mname == "last" {
		ety := cx.list_elem(rty)
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		idx := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one, span.clone())
		return cx.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			idx,
			span,
		)
	}

	if mname == "reversed" {
		ety := cx.list_elem(rty)
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_local(f"__rv_s_{tag_n}", rty, false)
		out_id := cx.declare_local(f"__rv_o_{tag_n}", rty, true)
		idx_id := cx.declare_local(f"__rv_i_{tag_n}", TY_INT, true)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		lex := cx.hir.push_extra(0)
		empty_l := cx.hir.add_node(HK_LIST_LIT, rty, lex, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
		init_i := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, init_i, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_GE, TY_BOOL, g_i0, z0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		optr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
		app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, optr, el, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one1 := cx.emit_int_lit(TY_INT, 1, span.clone())
		dec := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i2, one1, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, dec, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [app, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
		return cx.emit_block_expr(rty, [d_src, d_out, d_idx, wloop, fin], span)
	}

	argc := args.length()

	if mname == "take" and argc == 1 {
		cnt_h := args[0]
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_local(f"__tk_s_{tag_n}", rty, false)
		cnt_id := cx.declare_local(f"__tk_c_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		d_cnt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, cnt_id, cnt_h, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		g_c := cx.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
		end_h := emit_clamp_index(cx, g_c, ln, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		res := emit_list_slice_copy(cx, g_s1, rty, z0, end_h, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [d_src, d_cnt, fin], span)
	}

	if mname == "drop" and argc == 1 {
		cnt_h := args[0]
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_local(f"__dr_s_{tag_n}", rty, false)
		cnt_id := cx.declare_local(f"__dr_c_{tag_n}", TY_INT, false)
		len_id := cx.declare_local(f"__dr_n_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		d_cnt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, cnt_id, cnt_h, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_c := cx.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
		g_n0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		start_h := emit_clamp_index(cx, g_c, g_n0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_n1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		res := emit_list_slice_copy(cx, g_s1, rty, start_h, g_n1, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [d_src, d_cnt, d_len, fin], span)
	}

	if mname == "concat" and argc == 1 {
		other_h := args[0]
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_local(f"__cc_{tag_n}", rty, true)
		cloned := cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, cloned, span.clone())
		optr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
		ext := cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, optr, other_h, span.clone())
		g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
		return cx.emit_block_expr(rty, [d_out, ext, fin], span)
	}

	if mname == "sorted" {
		if argc == 0 {
			tag_n := cx.hir.tags.length()
			out_id := cx.declare_local(f"__sd_{tag_n}", rty, true)
			cloned := cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
			d_out := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				cloned,
				span.clone(),
			)
			optr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			srt := cx.hir.add_node(HK_LIST_SORT, TY_VOID, optr, 0, span.clone())
			g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
			return cx.emit_block_expr(rty, [d_out, srt, fin], span)
		}

		if argc == 1 {
			cmp_h := args[0]
			tag_n := cx.hir.tags.length()
			out_id := cx.declare_local(f"__sd_{tag_n}", rty, true)
			cloned := cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
			d_out := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				cloned,
				span.clone(),
			)
			var stmts = [d_out]
			stmts.append_all(emit_list_sort_body(cx, out_id, rty, cmp_h, span.clone()))

			g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
			stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone()))
			return cx.emit_block_expr(rty, stmts, span)
		}
	}

	if mname == "contains" and argc == 1 {
		ety := cx.list_elem(rty)
		needle_h := coerce_expr(cx, args[0], ety, span.clone())
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_local(f"__cn_s_{tag_n}", rty, false)
		ndl_id := cx.declare_local(f"__cn_n_{tag_n}", ety, false)
		res_id := cx.declare_local(f"__cn_r_{tag_n}", TY_BOOL, true)
		idx_id := cx.declare_local(f"__cn_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_local(f"__cn_l_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		d_ndl := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ndl_id, needle_h, span.clone())
		bf := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		d_res := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, bf, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		c_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		c_not := cx.hir.add_node(HK_NOT, TY_BOOL, g_r0, 0, span.clone())
		cond := cx.hir.add_node(HK_AND, TY_BOOL, c_lt, c_not, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		g_n := cx.hir.add_node(HK_LOCAL_GET, ety, ndl_id, 0, span.clone())
		eq_op := if ety == TY_STRING { HK_STR_EQ } else { HK_CMP_EQ }
		eq := cx.hir.add_node(eq_op, TY_BOOL, el, g_n, span.clone())
		bt := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		set_r := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, res_id, bt, span.clone())
		then_b := cx.emit_block_expr(TY_VOID, [set_r], span.clone())
		ie := cx.hir.push_extra(then_b)
		_el := cx.hir.push_extra(HIR_NONE)
		if_eq := cx.hir.add_node(HK_IF, TY_VOID, eq, ie, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [if_eq, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_BOOL, g_r1, 0, span.clone())
		return cx.emit_block_expr(
			TY_BOOL,
			[d_src, d_ndl, d_res, d_idx, d_len, wloop, fin],
			span,
		)
	}

	if mname == "repeated" and argc == 1 {
		cnt_h := args[0]
		return cx.hir.add_node(HK_LIST_REPEAT, rty, recv_val, cnt_h, span)
	}

	if mname == "join" and argc == 1 {
		sep_h := args[0]
		return cx.hir.add_node(HK_LIST_JOIN, TY_STRING, recv_val, sep_h, span)
	}

	if mname == "get" and argc == 1 {
		idx_h := args[0]
		ety := cx.list_elem(rty)
		return cx.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			idx_h,
			span,
		)
	}

	if ptr_h == HIR_NONE { return HIR_NONE }

	if mname == "append" and argc == 1 {
		ety := cx.list_elem(rty)
		val_h := coerce_expr(cx, args[0], ety, span.clone())
		return cx.hir.add_node(HK_LIST_APPEND, TY_VOID, ptr_h, val_h, span)
	}

	if (mname == "append_all" or mname == "extend") and argc == 1 {
		other_h := args[0]
		return cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, ptr_h, other_h, span)
	}

	if mname == "clear" {
		return cx.hir.add_node(HK_LIST_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	if mname == "pop" {
		ety := cx.list_elem(rty)
		return cx.hir.add_node(HK_LIST_POP, make_nullable_ty(ety), ptr_h, 0, span)
	}

	if mname == "sort" {
		if argc == 0 {
			return cx.hir.add_node(HK_LIST_SORT, TY_VOID, ptr_h, 0, span)
		}

		if argc == 1 and recv_local != HIR_NONE {
			stmts := emit_list_sort_body(cx, recv_local, rty, args[0], span.clone())
			return cx.emit_block_expr(TY_VOID, stmts, span)
		}
	}

	if mname == "remove" and argc == 1 {
		idx_h := args[0]
		return cx.hir.add_node(HK_LIST_REMOVE, TY_VOID, ptr_h, idx_h, span)
	}

	if mname == "set" and argc == 2 {
		ety := cx.list_elem(rty)
		idx_h := args[0]
		val_h := coerce_expr(cx, args[1], ety, span.clone())
		hex := cx.hir.push_extra(idx_h)
		_v := cx.hir.push_extra(val_h)
		return cx.hir.add_node(HK_LIST_SET, TY_VOID, ptr_h, hex, span)
	}

	return HIR_NONE
}

export fn emit_map_method(
	var cx Checker,
	recv_val,
	ptr_h,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	kt := cx.map_key(rty)
	vt := cx.map_val(rty)
	if mname == "length" {
		return cx.hir.add_node(HK_MAP_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := cx.hir.add_node(HK_MAP_LEN, TY_INT, recv_val, 0, span.clone())
		z_idx := cx.hir.add_int(0)
		z := cx.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "clone" {
		return cx.hir.add_node(HK_MAP_CLONE, rty, recv_val, 0, span)
	}

	if mname == "keys" {
		lt := cx.intern_list_ty(kt)
		return cx.hir.add_node(HK_MAP_KEYS, lt, recv_val, 0, span)
	}

	if mname == "values" {
		lt := cx.intern_list_ty(vt)
		return cx.hir.add_node(HK_MAP_VALUES, lt, recv_val, 0, span)
	}

	if mname == "entries" {
		ename := f"MapEntry_{map_idx(rty)}"
		var esid UInt32 = 0
		var found_es = false

		for si in 0..cx.hir.structs.length() {
			if cx.hir.structs[si].name == ename {
				esid = si.to_uint32() or 0
				found_es = true
				break
			}
		}

		if not found_es {
			esid = cx.hir.structs.length().to_uint32() or 0
			cx.hir.structs.append(HirStruct(esid, ename, ["key", "value"], [kt, vt]))
		}

		lt := cx.intern_list_ty(TY_STRUCT_BASE + esid)
		return cx.hir.add_node(HK_MAP_ENTRIES, lt, recv_val, esid, span)
	}

	argc := args.length()

	if mname == "get" and argc == 1 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		return cx.hir.add_node(HK_MAP_GET, make_nullable_ty(vt), recv_val, kh, span)
	}

	if mname == "get_or" and argc == 2 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		fh := coerce_expr(cx, args[1], vt, span.clone())
		gh := cx.hir.add_node(
			HK_MAP_GET,
			make_nullable_ty(vt),
			recv_val,
			kh,
			span.clone(),
		)
		return cx.hir.add_node(HK_NULLABLE_OR, vt, gh, fh, span)
	}

	if mname == "contains" and argc == 1 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		return cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, recv_val, kh, span)
	}

	if ptr_h == HIR_NONE { return HIR_NONE }

	if (mname == "add" or mname == "set" or mname == "add_default") and argc == 2 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		vh := coerce_expr(cx, args[1], vt, span.clone())
		hex := cx.hir.push_extra(kh)
		_v := cx.hir.push_extra(vh)
		return cx.hir.add_node(HK_MAP_SET, TY_VOID, ptr_h, hex, span)
	}

	if mname == "clear" {
		return cx.hir.add_node(HK_MAP_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	if mname == "remove" and argc == 1 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		return cx.hir.add_node(HK_MAP_REMOVE, TY_VOID, ptr_h, kh, span)
	}

	return HIR_NONE
}

export fn emit_int_method(
	var cx Checker,
	recv_val,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	if mname == "to_int" or mname == "to_int64" {
		return cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span)
	}
	if mname == "to_int8" {
		return cx.hir.add_node(HK_CAST, TY_INT8, recv_val, 0, span)
	}
	if mname == "to_int16" {
		return cx.hir.add_node(HK_CAST, TY_INT16, recv_val, 0, span)
	}
	if mname == "to_int32" {
		return cx.hir.add_node(HK_CAST, TY_INT32, recv_val, 0, span)
	}
	if mname == "to_uint8" {
		return cx.hir.add_node(HK_CAST, TY_UINT8, recv_val, 0, span)
	}
	if mname == "to_uint16" {
		return cx.hir.add_node(HK_CAST, TY_UINT16, recv_val, 0, span)
	}
	if mname == "to_uint64" {
		return cx.hir.add_node(HK_CAST, TY_UINT64, recv_val, 0, span)
	}
	if mname == "to_float" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
	}
	if mname == "to_float32" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT32, recv_val, 0, span)
	}

	if mname == "to_string" {
		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		return cx.hir.add_node(HK_INT_TO_STR, TY_STRING, iv, 0, span)
	}

	if mname == "to_hex" {
		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		return cx.extern_runtime_call(
			"msrt_int_to_hex",
			[TY_INT],
			TY_STRING,
			[iv],
			span,
		)
	}

	if mname == "to_uint32" {
		if rty == TY_INT or type_display(rty) == "UInt64" {
			return cx.hir.add_node(
				HK_INT_TO_U32,
				make_nullable_ty(TY_UINT32),
				recv_val,
				0,
				span,
			)
		}
		return cx.hir.add_node(HK_CAST, TY_UINT32, recv_val, 0, span)
	}

	if mname == "abs" {
		z := cx.emit_int_lit(rty, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z, span.clone())
		neg := cx.hir.add_node(HK_NEG_CHECKED, rty, recv_val, 0, span.clone())
		iex := cx.hir.push_extra(neg)
		_e := cx.hir.push_extra(recv_val)
		return cx.hir.add_node(HK_IF, rty, cond, iex, span)
	}

	if mname == "sign" {
		z := cx.emit_int_lit(rty, 0, span.clone())
		return cx.emit_sign_cmp(recv_val, z, span)
	}

	if mname == "compare" and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		return cx.emit_sign_cmp(recv_val, other, span)
	}

	return HIR_NONE
}

export fn emit_float_method(
	var cx Checker,
	recv_val,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	if mname == "to_string" {
		return cx.hir.add_node(HK_FLOAT_TO_STR, TY_STRING, recv_val, 0, span)
	}
	if mname == "truncate_to_int" or mname == "to_int" {
		return cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span)
	}
	if mname == "to_float" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
	}
	if mname == "to_float32" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT32, recv_val, 0, span)
	}

	if mname == "abs" {
		z := cx.emit_float_lit(rty, "0.0", span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z, span.clone())
		neg := cx.hir.add_node(HK_NEG_CHECKED, rty, recv_val, 0, span.clone())
		iex := cx.hir.push_extra(neg)
		_e := cx.hir.push_extra(recv_val)
		return cx.hir.add_node(HK_IF, rty, cond, iex, span)
	}

	if mname == "sign" {
		z := cx.emit_float_lit(rty, "0.0", span.clone())
		return cx.emit_sign_cmp(recv_val, z, span)
	}

	if mname == "is_nan" {
		return cx.hir.add_node(HK_CMP_NE, TY_BOOL, recv_val, recv_val, span)
	}

	if mname == "is_finite" {
		diff := cx.hir.add_node(HK_SUB_CHECKED, rty, recv_val, recv_val, span.clone())
		z := cx.emit_float_lit(rty, "0.0", span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, diff, z, span)
	}

	if mname == "is_infinite" {
		not_nan := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, recv_val, recv_val, span.clone())
		diff := cx.hir.add_node(HK_SUB_CHECKED, rty, recv_val, recv_val, span.clone())
		z := cx.emit_float_lit(rty, "0.0", span.clone())
		fin := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, diff, z, span.clone())
		not_fin := cx.hir.add_node(HK_NOT, TY_BOOL, fin, 0, span.clone())
		return cx.hir.add_node(HK_AND, TY_BOOL, not_nan, not_fin, span)
	}

	if (
		mname == "floor"
		or mname == "ceil"
		or mname == "round"
		or mname == "trunc"
		or mname == "sqrt"
	) {
		fv := if rty == TY_FLOAT64 {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span.clone())
		}
		res := cx.extern_runtime_call(
			mname,
			[TY_FLOAT64],
			TY_FLOAT64,
			[fv],
			span.clone(),
		)
		return if rty == TY_FLOAT64 {
			res
		} else {
			cx.hir.add_node(HK_CAST, rty, res, 0, span)
		}
	}

	if mname == "compare" and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		return cx.emit_sign_cmp(recv_val, other, span)
	}

	return HIR_NONE
}

export fn emit_bool_method(
	var cx Checker,
	recv_val UInt32,
	mname String,
	move span Span,
) UInt32 {
	if mname == "to_string" {
		t_sid := cx.hir.strings.intern("true")
		f_sid := cx.hir.strings.intern("false")
		t_node := cx.hir.add_node(HK_STR_LIT, TY_STRING, t_sid, 0, span.clone())
		f_node := cx.hir.add_node(HK_STR_LIT, TY_STRING, f_sid, 0, span.clone())
		iex := cx.hir.push_extra(t_node)
		_f := cx.hir.push_extra(f_node)
		return cx.hir.add_node(HK_IF, TY_STRING, recv_val, iex, span)
	}

	return HIR_NONE
}

export fn emit_result_method(
	var cx Checker,
	recv_val,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	if mname == "is_ok" {
		return cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, recv_val, 0, span)
	}

	if mname == "is_error" {
		ok_h := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, recv_val, 0, span.clone())
		return cx.hir.add_node(HK_NOT, TY_BOOL, ok_h, 0, span)
	}

	if mname == "get" {
		return cx.hir.add_node(HK_RES_UNWRAP_OK, result_ok(rty), recv_val, 0, span)
	}
	if mname == "err" {
		return cx.hir.add_node(HK_RES_UNWRAP_ERR, TY_STRING, recv_val, 0, span)
	}

	if mname == "get_or" and args.length() == 1 {
		ok_ty := result_ok(rty)
		fb := coerce_expr(cx, args[0], ok_ty, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, ok_ty, recv_val, fb, span)
	}

	return HIR_NONE
}

export fn emit_promise_method(
	var cx Checker,
	recv_val,
	rty UInt32,
	mname String,
	move span Span,
) UInt32 {
	if mname == "wait" {
		inner := cx.promise_inner(rty)
		return cx.hir.add_node(
			HK_PROMISE_WAIT,
			make_result_ty(inner),
			recv_val,
			0,
			span,
		)
	}

	return HIR_NONE
}

export fn emit_binary_op(
	var cx Checker,
	op,
	lhs_raw,
	rhs_raw UInt32,
	move span Span,
) UInt32 {
	lty_raw := cx.hir.ty(lhs_raw)
	rty_raw := cx.hir.ty(rhs_raw)

	if op == BOP_OR and is_nullable_ty(lty_raw) {
		inner := nullable_inner(lty_raw)
		rhs := coerce_expr(cx, rhs_raw, inner, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_OR and is_result_ty(lty_raw) {
		inner := result_ok(lty_raw)
		rhs := coerce_expr(cx, rhs_raw, inner, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_AND or op == BOP_OR {
		if lty_raw != TY_ERROR and lty_raw != TY_BOOL {
			cx.report(
				span.clone(),
				f"logical operator requires Bool, found {type_display(lty_raw)}",
			)
		}
		if rty_raw != TY_ERROR and rty_raw != TY_BOOL {
			cx.report(
				span.clone(),
				f"logical operator requires Bool, found {type_display(rty_raw)}",
			)
		}

		hk := if op == BOP_AND { HK_AND } else { HK_OR }
		return cx.hir.add_node(hk, TY_BOOL, lhs_raw, rhs_raw, span)
	}

	if (op == BOP_EQ or op == BOP_NE) and (lty_raw == TY_NULL or rty_raw == TY_NULL) {
		opt_n := if lty_raw == TY_NULL { rhs_raw } else { lhs_raw }
		is_s := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, opt_n, 0, span.clone())
		if op == BOP_NE { return is_s }

		return cx.hir.add_node(HK_NOT, TY_BOOL, is_s, 0, span)
	}

	if (op == BOP_EQ or op == BOP_NE) and lty_raw == TY_STRING and rty_raw == TY_STRING {
		eq_n := cx.hir.add_node(HK_STR_EQ, TY_BOOL, lhs_raw, rhs_raw, span.clone())
		if op == BOP_EQ { return eq_n }

		return cx.hir.add_node(HK_NOT, TY_BOOL, eq_n, 0, span)
	}

	if op == BOP_RANGE {
		lty := cx.intern_list_ty(TY_INT)
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_local(f"__rg_o_{tag_n}", lty, true)
		idx_id := cx.declare_local(f"__rg_i_{tag_n}", TY_INT, true)
		end_id := cx.declare_local(f"__rg_e_{tag_n}", TY_INT, false)
		lex := cx.hir.push_extra(0)
		empty_l := cx.hir.add_node(HK_LIST_LIT, lty, lex, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, lhs_raw, span.clone())
		d_end := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, rhs_raw, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_e0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_e0, span.clone())
		optr := cx.hir.add_node(HK_LOCAL_ADDR, lty, out_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, optr, g_i1, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [app, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_out := cx.hir.add_node(HK_LOCAL_GET, lty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, lty, g_out, 0, span.clone())
		return cx.emit_block_expr(lty, [d_out, d_idx, d_end, wloop, fin], span)
	}

	if op == BOP_ADD and lty_raw == TY_STRING and rty_raw == TY_STRING {
		return cx.hir.add_node(HK_STR_CONCAT, TY_STRING, lhs_raw, rhs_raw, span)
	}

	var lhs = lhs_raw
	var rhs = rhs_raw

	if is_int_type(lty_raw) and is_int_type(rty_raw) and lty_raw != rty_raw {
		if cx.hir.tag(rhs) == HK_INT_LIT {
			rhs = coerce_expr(cx, rhs, lty_raw, span.clone())
		} else if cx.hir.tag(lhs) == HK_INT_LIT {
			lhs = coerce_expr(cx, lhs, rty_raw, span.clone())
		}
	}

	if is_float_type(lty_raw) and is_float_type(rty_raw) and lty_raw != rty_raw {
		if cx.hir.tag(rhs) == HK_FLOAT_LIT {
			rhs = coerce_expr(cx, rhs, lty_raw, span.clone())
		} else if cx.hir.tag(lhs) == HK_FLOAT_LIT {
			lhs = coerce_expr(cx, lhs, rty_raw, span.clone())
		}
	}

	lty := cx.hir.ty(lhs)
	rty := cx.hir.ty(rhs)

	if op == BOP_EQ or op == BOP_NE {
		if lty != TY_ERROR and rty != TY_ERROR and lty != rty {
			cx.report(
				span.clone(),
				f"cannot compare {type_display(lty)} and {type_display(rty)}",
			)
		}

		if (
			is_list_ty(lty)
			or lty == TY_BYTES
			or is_nullable_ty(lty)
			or is_struct_ty(lty)
			or is_enum_ty(lty)
			or is_result_ty(lty)
		) {
			eq_h := emit_equal(cx, lhs, rhs, lty, span.clone())
			if op == BOP_EQ { return eq_h }

			return cx.hir.add_node(HK_NOT, TY_BOOL, eq_h, 0, span)
		}

		hk := if op == BOP_EQ { HK_CMP_EQ } else { HK_CMP_NE }
		return cx.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	if op == BOP_LT or op == BOP_LE or op == BOP_GT or op == BOP_GE {
		ok_ord := (
			(is_int_type(lty) and is_int_type(rty))
			or (is_float_type(lty) and is_float_type(rty))
			or (lty == TY_STRING and rty == TY_STRING)
		)
		if lty != TY_ERROR and rty != TY_ERROR and not ok_ord {
			cx.report(
				span.clone(),
				f"ordering comparison requires Int, found {type_display(lty)}",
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
		return cx.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	// Arithmetic ops: explicit checked operations in HIR.
	if lty != TY_ERROR and not is_int_type(lty) and not is_float_type(lty) {
		cx.report(span.clone(), f"arithmetic requires Int, found {type_display(lty)}")
	}
	if rty != TY_ERROR and not is_int_type(rty) and not is_float_type(rty) {
		cx.report(span.clone(), f"arithmetic requires Int, found {type_display(rty)}")
	}
	cx.bump_purity(PURITY_PARTIAL)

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
	return cx.hir.add_node(hk, lty, lhs, rhs, span)
}
