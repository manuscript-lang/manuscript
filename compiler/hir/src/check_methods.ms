// Built-in method emitters, structural equality, to_string, and binary operators.
import (
	report_logical_operands, report_operand_mismatch from "./check_operand_diag.ms",
	Checker from "./check_state.ms",
	coerce_expr, intern_set_ty, set_elem from "./check_types.ms",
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
	HK_LIST_INSERT,
	HK_LIST_JOIN,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_NEW,
	HK_LIST_POP,
	HK_LIST_REMOVE,
	HK_LIST_REPEAT,
	HK_LIST_SET,
	HK_LIST_SORT,
	HK_LIST_SORT_CMP,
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
	HK_MAP_NEW,
	HK_MAP_REMOVE,
	HK_MAP_SET,
	HK_MAP_UPDATE,
	HK_MAP_VALUES,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_NULLABLE_WRAP,
	HK_OR,
	HK_PTR_STORE,
	HK_RES_ERR,
	HK_RES_IS_OK,
	HK_RES_OK,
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
	HK_STR_VIEW,
	HK_STR_VIEW_BYTES,
	HK_SUB_CHECKED,
	HK_VALUE_CLONE,
	HK_WHILE,
	HirStruct,
	PURITY_PARTIAL from "./hir.ms",
	declared_name, type_show from "./type_show.ms",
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
	enum_idx,
	fn_ty_idx,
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
	is_unsigned_int,
	make_nullable_ty,
	map_idx,
	nullable_inner,
	struct_idx from "./types.ms",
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
	BOP_RANGE,
	BOP_SUB from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

export fn emit_equal(
	var cx Checker,
	lhs,
	rhs,
	ty UInt32,
	move span Span,
	depth Int = 0,
) UInt32 {
	if depth >= 8 {
		return cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span)
	}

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
		eq_el := emit_equal(cx, ea, eb, elem_ty, span.clone(), depth + 1)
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
		eq_in := emit_equal(cx, ua, ub, inner, span.clone(), depth + 1)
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
		a_id := cx.declare_compiler(f"__eqa_{tag_n}", ty, false)
		b_id := cx.declare_compiler(f"__eqb_{tag_n}", ty, false)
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
			feq := emit_equal(cx, fa, fb, fty, span.clone(), depth + 1)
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
			emit_equal(cx, ua, ub, ok_ty, span.clone(), depth + 1)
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
		eq_err := emit_equal(cx, ea, eb, err_ty, span.clone(), depth + 1)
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
			eq_v := emit_equal(cx, va, vb, vt, span.clone(), depth + 1)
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

export fn emit_to_string(
	var cx Checker,
	eh,
	ety UInt32,
	move span Span,
	depth Int = 0,
) UInt32 {
	if depth >= 8 {
		return cx.emit_str_lit("...", span)
	}
	if ety == TY_STRING { return eh }
	if is_word_ty(cx, ety) {
		return cx.extern_runtime_call(
			"msrt_bigint_to_string",
			[ety],
			TY_STRING,
			[eh],
			span,
		)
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
			os := emit_to_string(cx, uok, ok_ty, span.clone(), depth + 1)
			op0 := cx.emit_str_lit("ok(", span.clone())
			op1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, op0, os, span.clone())
			op2 := cx.emit_str_lit(")", span.clone())
			ok_str = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, op1, op2, span.clone())
		}

		g_r2 := cx.hir.add_node(HK_LOCAL_GET, ety, res_id, 0, span.clone())
		uerr := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		es := emit_to_string(cx, uerr, err_ty, span.clone(), depth + 1)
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
		el_raw := emit_to_string(cx, el, elem_ty, span.clone(), depth + 1)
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
		in_s := emit_to_string(cx, unw, inner, span.clone(), depth + 1)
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
		ks_s := emit_to_string(cx, g_kv0, kt, span.clone(), depth + 1)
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
		vs_s := emit_to_string(cx, val_v, vt, span.clone(), depth + 1)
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

	if is_struct_ty(ety) {
		st := cx.hir.structs[struct_idx(ety).to_int()].clone()
		mkey := f"{st.name}__to_string"
		mfid := cx.fn_id(mkey)

		// Only a `to_string()` that answers a String is the text form.
		if mfid != null and cx.hir.funcs[mfid.to_int()].ret_type == TY_STRING {
			cx.pending_funcs.append(mfid)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_STRING, mfid, cex, span)
		}

		// Default structural record formatting: TypeName(f0: v0, f1: v1) with fields
		// sorted by name.
		tag_n := cx.hir.tags.length()
		rec_id := cx.declare_compiler(f"__rs_{tag_n}", ety, false)
		d_rec := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, rec_id, eh, span.clone())
		var disp_name = st.name.clone()

		if disp_name.starts_with("m") {
			sep := disp_name.index_of("__")
			if sep != null {
				disp_name = disp_name.slice(sep + 2, disp_name.length())
			}
		}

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

			g_r := cx.hir.add_node(HK_LOCAL_GET, ety, rec_id, 0, span.clone())
			fval := cx.hir.add_node(
				HK_FIELD_GET,
				st.field_types[fi],
				g_r,
				fi.to_uint32() or 0,
				span.clone(),
			)
			fstr := emit_to_string(
				cx,
				fval,
				st.field_types[fi],
				span.clone(),
				depth + 1,
			)
			if fstr != HIR_NONE {
				acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, fstr, span.clone())
			}
		}

		close_p := cx.emit_str_lit(")", span.clone())
		acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, close_p, span.clone())

		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, acc, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [d_rec, fin], span)
	}

	if is_enum_ty(ety) {
		en := cx.hir.enums[enum_idx(ety)].clone()
		mkey := f"{en.name}__to_string"
		mfid := cx.fn_id(mkey)

		if mfid != null {
			cx.pending_funcs.append(mfid)

			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(eh)
			return cx.hir.add_node(HK_CALL, TY_STRING, mfid, cex, span)
		}
	}

	return HIR_NONE
}

// `slice(start, end)` on a list or Bytes: a copy of [start, end), or an Error when
// the bounds fall outside 0 <= start <= end <= length().
fn emit_list_join(var cx Checker, recv_val, rty, sep_h UInt32, move span Span) UInt32 {
	ety := cx.list_elem(rty)
	if ety == TY_STRING {
		return cx.hir.add_node(HK_LIST_JOIN, TY_STRING, recv_val, sep_h, span)
	}

	str_list_ty := cx.intern_list_ty(TY_STRING)
	tag_n := cx.hir.tags.length()
	src_id := cx.declare_compiler(f"__lj_s_{tag_n}", rty, false)
	out_id := cx.declare_compiler(f"__lj_o_{tag_n}", str_list_ty, true)
	len_id := cx.declare_compiler(f"__lj_l_{tag_n}", TY_INT, false)
	idx_id := cx.declare_compiler(f"__lj_i_{tag_n}", TY_INT, true)
	d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
	new_o := cx.hir.add_node(HK_LIST_NEW, str_list_ty, 0, 0, span.clone())
	d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, new_o, span.clone())
	g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
	d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
	g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
	el_s := emit_to_string(cx, el, ety, span.clone())
	o_addr := cx.hir.add_node(HK_LOCAL_ADDR, str_list_ty, out_id, 0, span.clone())
	app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, o_addr, el_s, span.clone())
	g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	one := cx.emit_int_lit(TY_INT, 1, span.clone())
	nxt := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
	set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, nxt, span.clone())
	wbody := cx.emit_block_expr(TY_VOID, [app, set_i], span.clone())
	wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
	g_o := cx.hir.add_node(HK_LOCAL_GET, str_list_ty, out_id, 0, span.clone())
	joined := cx.hir.add_node(HK_LIST_JOIN, TY_STRING, g_o, sep_h, span.clone())
	return cx.emit_block_expr(
		TY_STRING,
		[d_src, d_out, d_len, d_idx, wloop, joined],
		span,
	)
}

fn emit_list_chunks_windows(
	var cx Checker,
	is_chunks Bool,
	recv_val,
	rty,
	sz_h UInt32,
	move span Span,
) UInt32 {
	out_ty := cx.intern_list_ty(rty)
	tag_n := cx.hir.tags.length()
	src_id := cx.declare_compiler(f"__lcw_s_{tag_n}", rty, false)
	sz_id := cx.declare_compiler(f"__lcw_n_{tag_n}", TY_INT, false)
	len_id := cx.declare_compiler(f"__lcw_l_{tag_n}", TY_INT, false)
	out_id := cx.declare_compiler(f"__lcw_o_{tag_n}", out_ty, true)
	idx_id := cx.declare_compiler(f"__lcw_i_{tag_n}", TY_INT, true)
	d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
	d_sz := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, sz_id, sz_h, span.clone())
	g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
	d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
	new_o := cx.hir.add_node(HK_LIST_NEW, out_ty, 0, 0, span.clone())
	d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, new_o, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
	g_n0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, sz_id, 0, span.clone())
	z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
	pos_c := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_n0, z1, span.clone())
	var wloop = HIR_NONE

	if is_chunks {
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_n1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, sz_id, 0, span.clone())
		sum := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i1, g_n1, span.clone())
		end_id := cx.declare_compiler(f"__lcw_e_{tag_n}", TY_INT, false)
		d_end := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, sum, span.clone())
		g_e0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
		g_l1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		gt_l := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_e0, g_l1, span.clone())
		g_l2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		g_e1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
		cex := cx.hir.push_extra(g_l2)
		_ce := cx.hir.push_extra(g_e1)
		clamped := cx.hir.add_node(HK_IF, TY_INT, gt_l, cex, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		sl := emit_list_slice_copy(cx, g_s1, rty, g_i2, clamped, span.clone())
		o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_ty, out_id, 0, span.clone())
		app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, o_addr, sl, span.clone())
		g_e2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, g_e2, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [d_end, app, set_i], span.clone())
		wloop = cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
	} else {
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_n1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, sz_id, 0, span.clone())
		end_v := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i0, g_n1, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LE, TY_BOOL, end_v, g_l0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_n2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, sz_id, 0, span.clone())
		end2 := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, g_n2, span.clone())
		sl := emit_list_slice_copy(cx, g_s1, rty, g_i1, end2, span.clone())
		o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_ty, out_id, 0, span.clone())
		app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, o_addr, sl, span.clone())
		g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		nxt := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, nxt, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [app, set_i], span.clone())
		wloop = cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
	}

	iex := cx.hir.push_extra(wloop)
	_ie := cx.hir.push_extra(HIR_NONE)
	guarded := cx.hir.add_node(HK_IF, TY_VOID, pos_c, iex, span.clone())
	g_o := cx.hir.add_node(HK_LOCAL_GET, out_ty, out_id, 0, span.clone())
	return cx.emit_block_expr(
		out_ty,
		[d_src, d_sz, d_len, d_out, d_idx, guarded, g_o],
		span,
	)
}

fn emit_list_truncate(
	var cx Checker,
	recv_local,
	recv_val,
	ptr_h,
	rty,
	arg0 UInt32,
	move span Span,
) UInt32 {
	tag_n := cx.hir.tags.length()
	tgt_id := cx.declare_compiler(f"__ltr_n_{tag_n}", TY_INT, false)
	d_tgt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, tgt_id, arg0, span.clone())
	g_tn := cx.hir.add_node(HK_LOCAL_GET, TY_INT, tgt_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	bad_n := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_tn, z0, span.clone())
	g_tn2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, tgt_id, 0, span.clone())
	n_str := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_tn2, 0, span.clone())
	p_msg := cx.emit_str_lit(
		"List.truncate: length must be 0 or more, found ",
		span.clone(),
	)
	f_msg := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, p_msg, n_str, span.clone())
	panic_h := cx.panic_call(f_msg, span.clone())
	fex := cx.hir.push_extra(panic_h)
	_fe := cx.hir.push_extra(HIR_NONE)
	chk_n := cx.hir.add_node(HK_IF, TY_VOID, bad_n, fex, span.clone())
	g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_l0, 0, span.clone())
	g_t0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, tgt_id, 0, span.clone())
	cond := cx.hir.add_node(HK_CMP_GT, TY_BOOL, ln, g_t0, span.clone())
	p0 := list_place(cx, recv_local, ptr_h, rty, span.clone())
	ety := cx.list_elem(rty)
	pop_h := cx.hir.add_node(HK_LIST_POP, make_nullable_ty(ety), p0, 0, span.clone())
	pop_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, pop_h, 0, span.clone())
	wbody := cx.emit_block_expr(TY_VOID, [pop_st], span.clone())
	wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
	return cx.emit_block_expr(TY_VOID, [d_tgt, chk_n, wloop], span)
}

fn emit_drain_bounds_check(
	var cx Checker,
	st_id,
	en_id,
	len_id UInt32,
	move span Span,
) UInt32 {
	g_sc0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	b1 := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_sc0, z0, span.clone())
	g_ec0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
	g_sc1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
	b2 := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_ec0, g_sc1, span.clone())
	g_ec1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
	g_lc0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	b3 := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_ec1, g_lc0, span.clone())
	b12 := cx.hir.add_node(HK_OR, TY_BOOL, b1, b2, span.clone())
	bad_r := cx.hir.add_node(HK_OR, TY_BOOL, b12, b3, span.clone())
	g_lm := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	l_s := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_lm, 0, span.clone())
	g_sm := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
	s_s := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_sm, 0, span.clone())
	g_em := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
	e_s := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_em, 0, span.clone())
	m0 := cx.emit_str_lit(
		"List.drain: start/end must satisfy 0 <= start <= end <= ",
		span.clone(),
	)
	m1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m0, l_s, span.clone())
	m2 := cx.emit_str_lit("; found start ", span.clone())
	m3 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m1, m2, span.clone())
	m4 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m3, s_s, span.clone())
	m5 := cx.emit_str_lit(" and end ", span.clone())
	m6 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m4, m5, span.clone())
	m7 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m6, e_s, span.clone())
	dp := cx.panic_call(m7, span.clone())
	dex := cx.hir.push_extra(dp)
	_de := cx.hir.push_extra(HIR_NONE)
	return cx.hir.add_node(HK_IF, TY_VOID, bad_r, dex, span)
}

fn emit_slice_result(
	var cx Checker,
	recv_val,
	rty,
	start_h,
	end_h UInt32,
	move span Span,
) UInt32 {
	res_ty := cx.make_result_ty(rty)
	tag_n := cx.hir.tags.length()
	src_id := cx.declare_compiler(f"__lsl_s_{tag_n}", rty, false)
	st_id := cx.declare_compiler(f"__lsl_a_{tag_n}", TY_INT, false)
	en_id := cx.declare_compiler(f"__lsl_b_{tag_n}", TY_INT, false)
	len_id := cx.declare_compiler(f"__lsl_l_{tag_n}", TY_INT, false)
	d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
	d_st := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, st_id, start_h, span.clone())
	d_en := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, en_id, end_h, span.clone())
	g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
	d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
	g_a0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	c1 := cx.hir.add_node(HK_CMP_GE, TY_BOOL, g_a0, z0, span.clone())
	g_a1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
	g_b0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
	c2 := cx.hir.add_node(HK_CMP_LE, TY_BOOL, g_a1, g_b0, span.clone())
	g_b1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
	g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	c3 := cx.hir.add_node(HK_CMP_LE, TY_BOOL, g_b1, g_l0, span.clone())
	c12 := cx.hir.add_node(HK_AND, TY_BOOL, c1, c2, span.clone())
	ok_c := cx.hir.add_node(HK_AND, TY_BOOL, c12, c3, span.clone())
	g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	g_a2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
	g_b2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
	sl := emit_list_slice_copy(cx, g_s1, rty, g_a2, g_b2, span.clone())
	ok_h := cx.hir.add_node(HK_RES_OK, res_ty, sl, 0, span.clone())
	err_s := cx.emit_error_msg("slice out of range", span.clone())
	err_h := cx.hir.add_node(HK_RES_ERR, res_ty, err_s, 0, span.clone())
	ie := cx.hir.push_extra(ok_h)
	_eb := cx.hir.push_extra(err_h)
	if_h := cx.hir.add_node(HK_IF, res_ty, ok_c, ie, span.clone())
	return cx.emit_block_expr(res_ty, [d_src, d_st, d_en, d_len, if_h], span)
}

fn emit_list_slice_copy(
	var cx Checker,
	recv_val,
	rty,
	start_h,
	end_h UInt32,
	move span Span,
) UInt32 {
	ety := if rty == TY_BYTES {
		TY_UINT8
	} else {
		cx.list_elem(rty)
	}
	tag_n := cx.hir.tags.length()
	src_id := cx.declare_compiler(f"__sl_s_{tag_n}", rty, false)
	out_id := cx.declare_compiler(f"__sl_o_{tag_n}", rty, true)
	idx_id := cx.declare_compiler(f"__sl_i_{tag_n}", TY_INT, true)
	end_id := cx.declare_compiler(f"__sl_e_{tag_n}", TY_INT, false)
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
	copy := cx.hir.add_node(HK_VALUE_CLONE, ety, el, 0, span.clone())
	app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, out_ptr, copy, span.clone())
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
	recv_val,
	ptr_h,
	rty,
	cmp_h UInt32,
	move span Span,
	by_key Bool = false,
) List[UInt32] {
	ety := cx.list_elem(rty)
	tag_n := cx.hir.tags.length()

	// No comparator: the elements order by `>`.
	has_cmp := cmp_h != HIR_NONE
	cmp_ty := if has_cmp {
		cx.hir.ty(cmp_h)
	} else {
		TY_INT
	}
	cmp_id := cx.declare_compiler(f"__sc_{tag_n}", cmp_ty, false)
	len_id := cx.declare_compiler(f"__sn_{tag_n}", TY_INT, false)
	i_id := cx.declare_compiler(f"__si_{tag_n}", TY_INT, true)
	j_id := cx.declare_compiler(f"__sj_{tag_n}", TY_INT, true)
	key_id := cx.declare_compiler(f"__sk_{tag_n}", ety, false)
	var d_cmp = HIR_NONE
	g_o0 := list_read(cx, out_id, recv_val, rty, span.clone())
	ln_e := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_o0, 0, span.clone())
	d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_e, span.clone())
	one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
	d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, one0, span.clone())
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	g_n0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	outer_cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_n0, span.clone())
	g_o1 := list_read(cx, out_id, recv_val, rty, span.clone())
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
	g_o2 := list_read(cx, out_id, recv_val, rty, span.clone())
	g_j1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	oj := cx.hir.add_node(HK_LIST_GET, ety, g_o2, g_j1, span.clone())
	g_key0 := cx.hir.add_node(HK_LOCAL_GET, ety, key_id, 0, span.clone())
	var cmp_gt0 = cx.hir.add_node(HK_CMP_GT, TY_BOOL, oj, g_key0, span.clone())

	if has_cmp {
		d_cmp = cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, cmp_id, cmp_h, span.clone())

		g_cmp := cx.hir.add_node(HK_LOCAL_GET, cmp_ty, cmp_id, 0, span.clone())
		cex := cx.hir.push_extra(2)
		_a0 := cx.hir.push_extra(oj)
		_a1 := cx.hir.push_extra(g_key0)
		cmp_res := cx.hir.add_node(HK_INDIRECT_CALL, TY_INT, g_cmp, cex, span.clone())
		z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
		cmp_gt0 = cx.hir.add_node(HK_CMP_GT, TY_BOOL, cmp_res, z1, span.clone())

		if by_key {
			// The comparator is a key function: the elements order by their keys.
			kty := cx.hir.fn_sig_rets[fn_ty_idx(cmp_ty)]
			g_ka := cx.hir.add_node(HK_LOCAL_GET, cmp_ty, cmp_id, 0, span.clone())
			ex_a := cx.hir.push_extra(1)
			_ka0 := cx.hir.push_extra(oj)
			key_a := cx.hir.add_node(HK_INDIRECT_CALL, kty, g_ka, ex_a, span.clone())
			g_kb := cx.hir.add_node(HK_LOCAL_GET, cmp_ty, cmp_id, 0, span.clone())
			ex_b := cx.hir.push_extra(1)
			_kb0 := cx.hir.push_extra(g_key0)
			key_b := cx.hir.add_node(HK_INDIRECT_CALL, kty, g_kb, ex_b, span.clone())

			if kty == TY_STRING {
				order := cx.extern_runtime_call(
					"msrt_string_compare",
					[TY_STRING, TY_STRING],
					TY_INT,
					[key_a, key_b],
					span.clone(),
				)
				z2 := cx.emit_int_lit(TY_INT, 0, span.clone())
				cmp_gt0 = cx.hir.add_node(HK_CMP_GT, TY_BOOL, order, z2, span.clone())
			} else {
				cmp_gt0 = cx.hir.add_node(
					HK_CMP_GT,
					TY_BOOL,
					key_a,
					key_b,
					span.clone(),
				)
			}
		}
	}

	inner_cond := cx.hir.add_node(HK_AND, TY_BOOL, j_ge0, cmp_gt0, span.clone())
	g_j2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one2 := cx.emit_int_lit(TY_INT, 1, span.clone())
	jp1 := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_j2, one2, span.clone())
	g_o3 := list_read(cx, out_id, recv_val, rty, span.clone())
	g_j3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	oj2 := cx.hir.add_node(HK_LIST_GET, ety, g_o3, g_j3, span.clone())
	optr0 := list_place(cx, out_id, ptr_h, rty, span.clone())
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
	optr1 := list_place(cx, out_id, ptr_h, rty, span.clone())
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
	if not has_cmp { return [d_len, d_i, oloop] }

	return [d_cmp, d_len, d_i, oloop]
}

export fn builtin_param_names(rty UInt32, mname String) List[String] {
	if is_list_ty(rty) {
		if mname == "get_or" { return ["index", "default"] }
		if mname == "insert" or mname == "replace" or mname == "set" {
			return ["index", "value"]
		}
		if mname == "splice" { return ["start", "delete_count", "replacement"] }
		if mname == "swap" { return ["first", "second"] }
		if mname == "slice" or mname == "drain" { return ["start", "end"] }
		if mname == "fold" { return ["initial", "step"] }

		return []
	}

	if rty == TY_STRING {
		if mname == "normalize" { return ["form", "max_bytes"] }
		if mname == "replace" or mname == "replace_first" { return ["old", "new"] }
		if mname == "slice" { return ["start", "end"] }
		if mname == "pad_start" or mname == "pad_end" { return ["width", "fill"] }
		if mname == "compare" { return ["other"] }

		return []
	}

	if rty == TY_BYTES {
		if mname == "get_or" { return ["index", "default"] }
		if mname == "slice" or mname == "view" or mname == "decode_utf8_range" {
			return ["start", "end"]
		}
		if mname == "with_value" { return ["index", "value"] }

		return []
	}

	if is_map_ty(rty) {
		if mname == "get_or" { return ["key", "default"] }
		if mname == "add" or mname == "set" or mname == "add_default" {
			return ["key", "value"]
		}
		if mname == "update" { return ["key", "initial", "step"] }

		return []
	}

	if is_float_type(rty) {
		if mname == "to_fixed" or mname == "to_exponential" { return ["digits"] }
		if mname == "to_precision" { return ["precision"] }
		if mname == "compare" { return ["other"] }

		return []
	}

	if is_int_type(rty) {
		if mname == "compare" { return ["other"] }
		return []
	}

	if is_result_ty(rty) {
		if mname == "get_or" { return ["default"] }
		return []
	}

	return []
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
			or mname == "parse_float"
			or mname == "trim"
			or mname == "view"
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
				or mname == "cut_prefix"
				or mname == "cut_suffix"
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
				or mname == "values"
				or mname == "reversed"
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
				or mname == "contains"
				or mname == "starts_with"
				or mname == "ends_with"
				or mname == "index_of"
				or mname == "last_index_of"
				or mname == "split"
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
				or mname == "with_value"
				or mname == "set"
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
			or mname == "reverse"
			or mname == "distinct"
			or mname == "clear"
			or mname == "pop"
			or mname == "sum"
			or mname == "min"
			or mname == "max"
			or mname == "keys"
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
				or mname == "index_of"
				or mname == "repeated"
				or mname == "join"
				or mname == "get"
				or mname == "append"
				or mname == "append_all"
				or mname == "extend"
				or mname == "remove"
				or mname == "prepend"
				or mname == "truncate"
				or mname == "any"
				or mname == "all"
				or mname == "count"
				or mname == "for_each"
				or mname == "find"
				or mname == "find_index"
				or mname == "flat_map"
				or mname == "sorted_by_key"
				or mname == "chunks"
				or mname == "windows"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(
				mname == "set"
				or mname == "get_or"
				or mname == "insert"
				or mname == "replace"
				or mname == "swap"
				or mname == "slice"
				or mname == "drain"
				or mname == "fold"
			)
			and argc == 2
		) {
			return true
		}
		if mname == "splice" and argc == 3 { return true }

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
		if (
			(
				mname == "get"
				or mname == "contains"
				or mname == "remove"
				or mname == "for_each"
				or mname == "all"
				or mname == "any"
			)
			and argc == 1
		) {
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
		if mname == "update" and argc == 3 { return true }

		return false
	}

	if is_set_ty(rty) {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "clone"
			or mname == "values"
			or mname == "clear"
		) {
			return true
		}
		if (
			(
				mname == "add"
				or mname == "contains"
				or mname == "remove"
				or mname == "union"
				or mname == "intersection"
				or mname == "difference"
				or mname == "symmetric_difference"
				or mname == "is_subset_of"
				or mname == "is_superset_of"
				or mname == "is_disjoint_from"
				or mname == "for_each"
				or mname == "map"
				or mname == "filter"
				or mname == "any"
				or mname == "all"
			)
			and argc == 1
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
			or mname == "to_decimal"
			or mname == "to_string"
			or mname == "to_hex"
			or mname == "to_binary"
			or mname == "abs"
			or mname == "sign"
		) {
			return true
		}
		if (mname == "compare" or mname == "min" or mname == "max") and argc == 1 {
			return true
		}

		return false
	}

	if is_float_type(rty) {
		if (
			mname == "to_string"
			or mname == "truncate_to_int"
			or mname == "to_int"
			or mname == "to_float"
			or mname == "to_float64"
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
		if (
			(
				mname == "compare"
				or mname == "min"
				or mname == "max"
				or mname == "to_fixed"
				or mname == "to_precision"
				or mname == "to_exponential"
			)
			and argc == 1
		) {
			return true
		}

		return false
	}

	if rty == TY_BOOL and mname == "to_string" { return true }

	if is_result_ty(rty) {
		if (
			mname == "is_ok"
			or mname == "is_error"
			or mname == "get"
			or mname == "err"
			or mname == "to_optional"
		) {
			return true
		}
		if (
			(
				mname == "get_or"
				or mname == "get_or_else"
				or mname == "map"
				or mname == "map_error"
				or mname == "and_then"
				or mname == "or_else"
			)
			and argc == 1
		) {
			return true
		}

		return false
	}

	return false
}

export fn needs_lvalue_ptr(rty UInt32, mname String) Bool {
	if rty == TY_BYTES {
		return (
			mname == "append"
			or mname == "append_bytes"
			or mname == "append_string"
			or mname == "clear"
			or mname == "set"
			or mname == "drain"
			or mname == "drain_string"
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
			or mname == "reverse"
			or mname == "insert"
			or mname == "splice"
			or mname == "replace"
			or mname == "swap"
			or mname == "prepend"
			or mname == "drain"
			or mname == "truncate"
		)
	}
	if is_map_ty(rty) {
		return (
			mname == "add"
			or mname == "set"
			or mname == "add_default"
			or mname == "clear"
			or mname == "remove"
			or mname == "update"
		)
	}
	if is_set_ty(rty) {
		return mname == "add" or mname == "remove" or mname == "clear"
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

		// Without a default an offset that starts no scalar faults (`HIR_NONE`).
		if argc >= 2 { def_h = args[1] }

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
	if mname == "parse_float" {
		return cx.extern_runtime_call(
			"msrt_string_parse_float",
			[TY_STRING],
			make_nullable_ty(TY_FLOAT64),
			[recv_val],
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
			return cx.hir.add_node(HK_STR_VIEW, TY_STRING, recv_val, hex, span)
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
		s_id := cx.declare_compiler(f"__ps_{tag_n}", TY_STRING, false)
		n_id := cx.declare_compiler(f"__pn_{tag_n}", TY_INT, false)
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

	if (mname == "cut_prefix" or mname == "cut_suffix") and argc == 1 {
		opt_ty := make_nullable_ty(TY_STRING)
		tag_n := cx.hir.tags.length()
		s_id := cx.declare_compiler(f"__cp_s_{tag_n}", TY_STRING, false)
		p_id := cx.declare_compiler(f"__cp_p_{tag_n}", TY_STRING, false)
		d_s := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, s_id, recv_val, span.clone())
		d_p := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, p_id, args[0], span.clone())
		gs0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		gp0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, p_id, 0, span.clone())
		hk_chk := if mname == "cut_prefix" {
			HK_STR_STARTS_WITH
		} else {
			HK_STR_ENDS_WITH
		}
		cond := cx.hir.add_node(hk_chk, TY_BOOL, gs0, gp0, span.clone())
		gs1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		gs2 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		gp1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, p_id, 0, span.clone())
		slen := cx.hir.add_node(HK_STR_LEN, TY_INT, gs2, 0, span.clone())
		plen := cx.hir.add_node(HK_STR_LEN, TY_INT, gp1, 0, span.clone())
		var st_h = HIR_NONE
		var en_h = HIR_NONE

		if mname == "cut_prefix" {
			st_h = plen
			en_h = slen
		} else {
			st_h = cx.emit_int_lit(TY_INT, 0, span.clone())
			en_h = cx.hir.add_node(HK_SUB_CHECKED, TY_INT, slen, plen, span.clone())
		}

		sex := cx.hir.push_extra(st_h)
		_e0 := cx.hir.push_extra(en_h)
		sl := cx.hir.add_node(HK_STR_SLICE, TY_STRING, gs1, sex, span.clone())
		wrapped := cx.hir.add_node(HK_NULLABLE_WRAP, opt_ty, sl, 0, span.clone())
		null_h := cx.hir.add_node(HK_NULL, opt_ty, 0, 0, span.clone())
		iex := cx.hir.push_extra(wrapped)
		_e1 := cx.hir.push_extra(null_h)
		res := cx.hir.add_node(HK_IF, opt_ty, cond, iex, span.clone())
		return cx.emit_block_expr(opt_ty, [d_s, d_p, res], span)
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

	if mname == "slice" and argc == 2 {
		return emit_slice_result(cx, recv_val, TY_BYTES, args[0], args[1], span)
	}

	if mname == "view" and argc == 2 {
		st_h := args[0]
		en_h := args[1]
		hex := cx.hir.push_extra(st_h)
		_e := cx.hir.push_extra(en_h)
		return cx.hir.add_node(HK_BYTES_VIEW, TY_BYTES, recv_val, hex, span)
	}

	if mname == "build" and argc == 0 {
		return recv_val
	}

	// The builder gives its bytes away and is left empty.
	if (mname == "drain" or mname == "drain_string") and argc == 0 {
		if ptr_h == HIR_NONE { return HIR_NONE }

		taken_id := cx.declare_compiler(
			f"__drain_{cx.hir.tags.length()}",
			TY_BYTES,
			false,
		)
		d_taken := cx.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			taken_id,
			recv_val,
			span.clone(),
		)
		fresh := cx.hir.add_node(HK_LIST_NEW, TY_BYTES, 0, 0, span.clone())
		reset := cx.hir.add_node(HK_PTR_STORE, TY_VOID, ptr_h, fresh, span.clone())
		g_taken := cx.hir.add_node(HK_LOCAL_GET, TY_BYTES, taken_id, 0, span.clone())
		out := if mname == "drain" {
			g_taken
		} else {
			cx.hir.add_node(
				HK_BYTES_DECODE_UTF8,
				make_nullable_ty(TY_STRING),
				g_taken,
				0,
				span.clone(),
			)
		}
		return cx.emit_block_expr(cx.hir.ty(out), [d_taken, reset, out], span)
	}

	if mname == "concat" and argc == 1 {
		other_h := args[0]
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_compiler(f"__bc_{tag_n}", TY_BYTES, true)
		cl := cx.hir.add_node(HK_LIST_CLONE, TY_BYTES, recv_val, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, cl, span.clone())
		p_out := cx.hir.add_node(HK_LOCAL_ADDR, TY_BYTES, out_id, 0, span.clone())
		ext := cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, p_out, other_h, span.clone())
		g_out := cx.hir.add_node(HK_LOCAL_GET, TY_BYTES, out_id, 0, span.clone())
		return cx.emit_block_expr(TY_BYTES, [d_out, ext, g_out], span)
	}

	if (mname == "to_list" or mname == "values") and argc == 0 {
		lty := cx.intern_list_ty(TY_UINT8)
		return cx.hir.add_node(HK_LIST_CLONE, lty, recv_val, 0, span)
	}

	if mname == "split" and argc == 1 {
		return cx.extern_runtime_call(
			"msrt_bytes_split",
			[TY_BYTES, TY_BYTES],
			cx.intern_list_ty(TY_BYTES),
			[recv_val, args[0]],
			span,
		)
	}
	if mname == "reversed" and argc == 0 {
		return cx.extern_runtime_call(
			"msrt_bytes_reversed",
			[TY_BYTES],
			TY_BYTES,
			[recv_val],
			span,
		)
	}

	if (
		(mname == "contains" or mname == "starts_with" or mname == "ends_with")
		and argc == 1
	) {
		sym := f"msrt_bytes_{mname}"
		return cx.extern_runtime_call(
			sym,
			[TY_BYTES, TY_BYTES],
			TY_BOOL,
			[recv_val, args[0]],
			span,
		)
	}

	if (mname == "index_of" or mname == "last_index_of") and argc == 1 {
		sym := f"msrt_bytes_{mname}"
		return cx.extern_runtime_call(
			sym,
			[TY_BYTES, TY_BYTES],
			make_nullable_ty(TY_INT),
			[recv_val, args[0]],
			span,
		)
	}

	if mname == "with_value" and argc == 2 {
		v_int := if cx.hir.ty(args[1]) == TY_INT {
			args[1]
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, args[1], 0, span.clone())
		}
		return cx.extern_runtime_call(
			"msrt_bytes_with_value",
			[TY_BYTES, TY_INT, TY_INT],
			TY_BYTES,
			[recv_val, args[0], v_int],
			span,
		)
	}

	if (
		mname == "append"
		or mname == "append_bytes"
		or mname == "append_string"
		or mname == "clear"
		or mname == "set"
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
		if mname == "set" and argc == 2 {
			return emit_bytes_set(cx, recv_val, ptr_h, args[0], args[1], span)
		}
	}

	return HIR_NONE
}

fn emit_bytes_set(
	var cx Checker,
	recv_val,
	ptr_h,
	idx_h,
	val_raw UInt32,
	move span Span,
) UInt32 {
	val_h := coerce_expr(cx, val_raw, TY_UINT8, span.clone())
	tag_n := cx.hir.tags.length()
	i_id := cx.declare_compiler(f"__bs_i_{tag_n}", TY_INT, false)
	l_id := cx.declare_compiler(f"__bs_l_{tag_n}", TY_INT, false)
	v_id := cx.declare_compiler(f"__bs_v_{tag_n}", TY_UINT8, false)
	d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, idx_h, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
	d_l := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, l_id, ln, span.clone())
	d_v := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, val_h, span.clone())
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	is_neg := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, z0, span.clone())
	g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, l_id, 0, span.clone())
	shifted := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i1, g_l0, span.clone())
	g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	aex := cx.hir.push_extra(shifted)
	_ae := cx.hir.push_extra(g_i2)
	adj_v := cx.hir.add_node(HK_IF, TY_INT, is_neg, aex, span.clone())
	a_id := cx.declare_compiler(f"__bs_a_{tag_n}", TY_INT, false)
	d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, adj_v, span.clone())
	g_a0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, a_id, 0, span.clone())
	z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
	b_lo := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_a0, z1, span.clone())
	g_a1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, a_id, 0, span.clone())
	g_l1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, l_id, 0, span.clone())
	b_hi := cx.hir.add_node(HK_CMP_GE, TY_BOOL, g_a1, g_l1, span.clone())
	bad := cx.hir.add_node(HK_OR, TY_BOOL, b_lo, b_hi, span.clone())
	g_l2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, l_id, 0, span.clone())
	neg_l := cx.hir.add_node(HK_NEG_CHECKED, TY_INT, g_l2, 0, span.clone())
	nl_s := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, neg_l, 0, span.clone())
	g_l3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, l_id, 0, span.clone())
	one := cx.emit_int_lit(TY_INT, 1, span.clone())
	lm1 := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_l3, one, span.clone())
	lm1_s := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, lm1, 0, span.clone())
	g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	i_s := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_i3, 0, span.clone())
	m0 := cx.emit_str_lit("BytesBuilder.set: index must be between ", span.clone())
	m1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m0, nl_s, span.clone())
	m2 := cx.emit_str_lit(" and ", span.clone())
	m3 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m1, m2, span.clone())
	m4 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m3, lm1_s, span.clone())
	m5 := cx.emit_str_lit(
		" (negative indexes count from the end), found ",
		span.clone(),
	)
	m6 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m4, m5, span.clone())
	m7 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m6, i_s, span.clone())
	panic_h := cx.panic_call(m7, span.clone())
	pex := cx.hir.push_extra(panic_h)
	_pe := cx.hir.push_extra(HIR_NONE)
	chk := cx.hir.add_node(HK_IF, TY_VOID, bad, pex, span.clone())
	g_a2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, a_id, 0, span.clone())
	g_v0 := cx.hir.add_node(HK_LOCAL_GET, TY_UINT8, v_id, 0, span.clone())
	sex := cx.hir.push_extra(g_a2)
	_se := cx.hir.push_extra(g_v0)
	set_h := cx.hir.add_node(HK_LIST_SET, TY_VOID, ptr_h, sex, span.clone())
	return cx.emit_block_expr(TY_VOID, [d_i, d_l, d_v, d_a, chk, set_h], span)
}

// A read of the list being mutated: its local, or the place expression when it is a
// path.
fn list_read(var cx Checker, recv_local, recv_val, rty UInt32, move span Span) UInt32 {
	if recv_local == HIR_NONE { return recv_val }
	return cx.hir.add_node(HK_LOCAL_GET, rty, recv_local, 0, span)
}

// The address of the list being mutated.
fn list_place(var cx Checker, recv_local, ptr_h, rty UInt32, move span Span) UInt32 {
	if recv_local == HIR_NONE { return ptr_h }
	return cx.hir.add_node(HK_LOCAL_ADDR, rty, recv_local, 0, span)
}

// `contains`, or with `want_index` `index_of`, over a list: a loop that stops at the first
// element equal to `needle`.
fn emit_list_search(
	var cx Checker,
	recv_val,
	rty,
	needle UInt32,
	want_index Bool,
	move span Span,
) UInt32 {
	ety := cx.list_elem(rty)
	needle_h := coerce_expr(cx, needle, ety, span.clone())
	tag_n := cx.hir.tags.length()
	src_id := cx.declare_compiler(f"__cn_s_{tag_n}", rty, false)
	ndl_id := cx.declare_compiler(f"__cn_n_{tag_n}", ety, false)
	res_id := cx.declare_compiler(f"__cn_r_{tag_n}", TY_BOOL, true)
	idx_id := cx.declare_compiler(f"__cn_i_{tag_n}", TY_INT, true)
	len_id := cx.declare_compiler(f"__cn_l_{tag_n}", TY_INT, false)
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

	if not want_index {
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_BOOL, g_r1, 0, span.clone())
		return cx.emit_block_expr(
			TY_BOOL,
			[d_src, d_ndl, d_res, d_idx, d_len, wloop, fin],
			span,
		)
	}

	// The loop steps past the match, so the index is one less than where it stopped.
	opt_ty := make_nullable_ty(TY_INT)
	g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	back := cx.emit_int_lit(TY_INT, 1, span.clone())
	at := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i3, back, span.clone())
	some := cx.hir.add_node(HK_NULLABLE_WRAP, opt_ty, at, 0, span.clone())
	none := cx.hir.add_node(HK_NULL, opt_ty, 0, 0, span.clone())
	fex := cx.hir.push_extra(some)
	_fe := cx.hir.push_extra(none)
	found := cx.hir.add_node(HK_IF, opt_ty, g_r1, fex, span.clone())
	return cx.emit_block_expr(
		opt_ty,
		[d_src, d_ndl, d_res, d_idx, d_len, wloop, found],
		span,
	)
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
	if mname == "distinct" {
		return cx.extern_runtime_call(
			"msrt_list_distinct",
			[rty],
			rty,
			[recv_val],
			span,
		)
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
		src_id := cx.declare_compiler(f"__rv_s_{tag_n}", rty, false)
		out_id := cx.declare_compiler(f"__rv_o_{tag_n}", rty, true)
		idx_id := cx.declare_compiler(f"__rv_i_{tag_n}", TY_INT, true)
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
		copy := cx.hir.add_node(HK_VALUE_CLONE, ety, el, 0, span.clone())
		app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, optr, copy, span.clone())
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
		src_id := cx.declare_compiler(f"__tk_s_{tag_n}", rty, false)
		cnt_id := cx.declare_compiler(f"__tk_c_{tag_n}", TY_INT, false)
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
		src_id := cx.declare_compiler(f"__dr_s_{tag_n}", rty, false)
		cnt_id := cx.declare_compiler(f"__dr_c_{tag_n}", TY_INT, false)
		len_id := cx.declare_compiler(f"__dr_n_{tag_n}", TY_INT, false)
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
		out_id := cx.declare_compiler(f"__cc_{tag_n}", rty, true)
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
			out_id := cx.declare_compiler(f"__sd_{tag_n}", rty, true)
			cloned := cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
			d_out := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				cloned,
				span.clone(),
			)
			g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
			optr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			srt := cx.hir.add_node(HK_LIST_SORT, TY_VOID, optr, 0, span.clone())
			return cx.emit_block_expr(rty, [d_out, srt, fin], span)
		}

		if argc == 1 {
			cmp_h := args[0]
			tag_n := cx.hir.tags.length()
			out_id := cx.declare_compiler(f"__sd_{tag_n}", rty, true)
			cloned := cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
			d_out := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				cloned,
				span.clone(),
			)
			optr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			srt := cx.hir.add_node(HK_LIST_SORT_CMP, TY_VOID, optr, cmp_h, span.clone())
			g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
			return cx.emit_block_expr(rty, [d_out, srt, fin], span)
		}
	}

	if mname == "sorted_by_key" and argc == 1 {
		key_h := args[0]
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_compiler(f"__sd_{tag_n}", rty, true)
		cloned := cx.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, cloned, span.clone())
		var stmts = [d_out]
		stmts.append_all(
			emit_list_sort_body(
				cx,
				out_id,
				HIR_NONE,
				HIR_NONE,
				rty,
				key_h,
				span.clone(),
				true,
			)
		)

		g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone()))
		return cx.emit_block_expr(rty, stmts, span)
	}

	if (mname == "contains" or mname == "index_of") and argc == 1 {
		return emit_list_search(cx, recv_val, rty, args[0], mname == "index_of", span)
	}

	if mname == "repeated" and argc == 1 {
		cnt_h := args[0]
		return cx.hir.add_node(HK_LIST_REPEAT, rty, recv_val, cnt_h, span)
	}

	if mname == "join" and argc == 1 {
		return emit_list_join(cx, recv_val, rty, args[0], span)
	}
	if (mname == "chunks" or mname == "windows") and argc == 1 {
		return emit_list_chunks_windows(
			cx,
			mname == "chunks",
			recv_val,
			rty,
			args[0],
			span,
		)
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

	if mname == "get_or" and argc == 2 {
		ety := cx.list_elem(rty)
		opt_h := cx.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			args[0],
			span.clone(),
		)
		fb := coerce_expr(cx, args[1], ety, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, ety, opt_h, fb, span)
	}

	if mname == "keys" {
		out_lty := cx.intern_list_ty(TY_INT)
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_compiler(f"__lk_o_{tag_n}", out_lty, true)
		idx_id := cx.declare_compiler(f"__lk_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__lk_l_{tag_n}", TY_INT, false)
		empty_o := cx.hir.add_node(HK_LIST_NEW, out_lty, 0, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_o, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_lty, out_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		app_h := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, o_addr, g_i1, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [app_h, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_o := cx.hir.add_node(HK_LOCAL_GET, out_lty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, out_lty, g_o, 0, span.clone())
		return cx.emit_block_expr(out_lty, [d_out, d_idx, d_len, wloop, fin], span)
	}

	if mname == "sum" {
		ety := cx.list_elem(rty)
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_compiler(f"__ls_s_{tag_n}", rty, false)
		acc_id := cx.declare_compiler(f"__ls_a_{tag_n}", ety, true)
		idx_id := cx.declare_compiler(f"__ls_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__ls_l_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		init_a := if is_float_type(ety) {
			cx.emit_float_lit(ety, "0.0", span.clone())
		} else {
			cx.emit_int_lit(ety, 0, span.clone())
		}
		d_acc := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, acc_id, init_a, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		g_a0 := cx.hir.add_node(HK_LOCAL_GET, ety, acc_id, 0, span.clone())
		add_h := cx.hir.add_node(HK_ADD_CHECKED, ety, g_a0, el, span.clone())
		set_a := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, add_h, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [set_a, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_a1 := cx.hir.add_node(HK_LOCAL_GET, ety, acc_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, ety, g_a1, 0, span.clone())
		return cx.emit_block_expr(ety, [d_src, d_acc, d_idx, d_len, wloop, fin], span)
	}

	if mname == "min" or mname == "max" {
		ety := cx.list_elem(rty)
		opt_ty := make_nullable_ty(ety)
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_compiler(f"__lmm_s_{tag_n}", rty, false)
		len_id := cx.declare_compiler(f"__lmm_l_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		is_emp := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, g_l0, z0, span.clone())
		nil_h := cx.hir.add_node(HK_NULL, opt_ty, 0, 0, span.clone())
		best_id := cx.declare_compiler(f"__lmm_b_{tag_n}", ety, true)
		idx_id := cx.declare_compiler(f"__lmm_i_{tag_n}", TY_INT, true)
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
		first_el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, z1, span.clone())
		d_best := cx.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			best_id,
			first_el,
			span.clone(),
		)
		one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, one0, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		wcond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l1, span.clone())
		g_s2 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, g_s2, g_i1, span.clone())
		el_id := cx.declare_compiler(f"__lmm_e_{tag_n}", ety, false)
		d_el := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, el_id, el, span.clone())
		g_e0 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
		g_b0 := cx.hir.add_node(HK_LOCAL_GET, ety, best_id, 0, span.clone())
		var cmp_h = HIR_NONE

		if ety == TY_STRING {
			sc := cx.extern_runtime_call(
				"msrt_string_compare",
				[TY_STRING, TY_STRING],
				TY_INT,
				[g_e0, g_b0],
				span.clone(),
			)
			z2 := cx.emit_int_lit(TY_INT, 0, span.clone())
			cmp_h = cx.hir.add_node(
				if mname == "min" { HK_CMP_LT } else { HK_CMP_GT },
				TY_BOOL,
				sc,
				z2,
				span.clone(),
			)
		} else {
			cmp_h = cx.hir.add_node(
				if mname == "min" { HK_CMP_LT } else { HK_CMP_GT },
				TY_BOOL,
				g_e0,
				g_b0,
				span.clone(),
			)
		}

		g_e1 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
		set_b := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, best_id, g_e1, span.clone())
		tb := cx.emit_block_expr(TY_VOID, [set_b], span.clone())
		ie2 := cx.hir.push_extra(tb)
		_el2 := cx.hir.push_extra(HIR_NONE)
		if_better := cx.hir.add_node(HK_IF, TY_VOID, cmp_h, ie2, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one1 := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one1, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [d_el, if_better, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, wcond, wbody, span.clone())
		g_b1 := cx.hir.add_node(HK_LOCAL_GET, ety, best_id, 0, span.clone())
		wrap := cx.hir.add_node(HK_NULLABLE_WRAP, opt_ty, g_b1, 0, span.clone())
		else_b := cx.emit_block_expr(opt_ty, [d_best, d_idx, wloop, wrap], span.clone())
		ie := cx.hir.push_extra(nil_h)
		_eb := cx.hir.push_extra(else_b)
		if_h := cx.hir.add_node(HK_IF, opt_ty, is_emp, ie, span.clone())
		return cx.emit_block_expr(opt_ty, [d_src, d_len, if_h], span)
	}

	if mname == "slice" and argc == 2 {
		return emit_slice_result(cx, recv_val, rty, args[0], args[1], span)
	}

	return emit_list_higher_order(
		cx,
		recv_val,
		ptr_h,
		recv_local,
		rty,
		mname,
		args,
		span,
	)
}

fn emit_list_higher_order(
	var cx Checker,
	recv_val,
	ptr_h,
	recv_local,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	argc := args.length()

	if (
		(
			mname == "any"
			or mname == "all"
			or mname == "count"
			or mname == "for_each"
			or mname == "find"
			or mname == "find_index"
			or mname == "flat_map"
		)
		and argc == 1
	) {
		ety := cx.list_elem(rty)
		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_compiler(f"__lho_s_{tag_n}", rty, false)
		fn_id := cx.declare_compiler(f"__lho_f_{tag_n}", fty, false)
		idx_id := cx.declare_compiler(f"__lho_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__lho_l_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		d_fn := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fn_id, fn_h, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())

		if mname == "for_each" {
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(el)
			call_h := cx.hir.add_node(HK_INDIRECT_CALL, TY_VOID, g_f, cex, span.clone())
			call_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [call_st, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			return cx.emit_block_expr(TY_VOID, [d_src, d_fn, d_idx, d_len, wloop], span)
		}

		if mname == "any" or mname == "all" {
			init_b := cx.hir.add_node(
				HK_BOOL_LIT,
				TY_BOOL,
				if mname == "all" { 1 } else { 0 },
				0,
				span.clone(),
			)
			res_id := cx.declare_compiler(f"__lho_r_{tag_n}", TY_BOOL, true)
			d_res := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				res_id,
				init_b,
				span.clone(),
			)
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			c_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_r0 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
			c_cont := if mname == "all" {
				g_r0
			} else {
				cx.hir.add_node(HK_NOT, TY_BOOL, g_r0, 0, span.clone())
			}
			cond := cx.hir.add_node(HK_AND, TY_BOOL, c_lt, c_cont, span.clone())
			g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(el)
			pred := cx.hir.add_node(HK_INDIRECT_CALL, TY_BOOL, g_f, cex, span.clone())
			trig := if mname == "all" {
				cx.hir.add_node(HK_NOT, TY_BOOL, pred, 0, span.clone())
			} else {
				pred
			}
			new_b := cx.hir.add_node(
				HK_BOOL_LIT,
				TY_BOOL,
				if mname == "all" { 0 } else { 1 },
				0,
				span.clone(),
			)
			set_r := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, res_id, new_b, span.clone())
			tb := cx.emit_block_expr(TY_VOID, [set_r], span.clone())
			ie := cx.hir.push_extra(tb)
			_el := cx.hir.push_extra(HIR_NONE)
			if_h := cx.hir.add_node(HK_IF, TY_VOID, trig, ie, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [if_h, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			g_r1 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, TY_BOOL, g_r1, 0, span.clone())
			return cx.emit_block_expr(
				TY_BOOL,
				[d_src, d_fn, d_idx, d_len, d_res, wloop, fin],
				span,
			)
		}

		if mname == "count" {
			cnt_id := cx.declare_compiler(f"__lho_c_{tag_n}", TY_INT, true)
			z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
			d_cnt := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, cnt_id, z1, span.clone())
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(el)
			pred := cx.hir.add_node(HK_INDIRECT_CALL, TY_BOOL, g_f, cex, span.clone())
			g_c0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
			one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc_c := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_c0, one0, span.clone())
			set_c := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, cnt_id, inc_c, span.clone())
			tb := cx.emit_block_expr(TY_VOID, [set_c], span.clone())
			ie := cx.hir.push_extra(tb)
			_el := cx.hir.push_extra(HIR_NONE)
			if_h := cx.hir.add_node(HK_IF, TY_VOID, pred, ie, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one1 := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one1, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [if_h, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			g_c1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, TY_INT, g_c1, 0, span.clone())
			return cx.emit_block_expr(
				TY_INT,
				[d_src, d_fn, d_idx, d_len, d_cnt, wloop, fin],
				span,
			)
		}

		if mname == "find" or mname == "find_index" {
			val_ty := if mname == "find" { ety } else { TY_INT }
			opt_ty := make_nullable_ty(val_ty)
			res_id := cx.declare_compiler(f"__lho_r_{tag_n}", opt_ty, true)
			fnd_id := cx.declare_compiler(f"__lho_d_{tag_n}", TY_BOOL, true)
			nil_h := cx.hir.add_node(HK_NULL, opt_ty, 0, 0, span.clone())
			d_res := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, nil_h, span.clone())
			bf := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
			d_fnd := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fnd_id, bf, span.clone())
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			c_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_d0 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, fnd_id, 0, span.clone())
			c_not := cx.hir.add_node(HK_NOT, TY_BOOL, g_d0, 0, span.clone())
			cond := cx.hir.add_node(HK_AND, TY_BOOL, c_lt, c_not, span.clone())
			g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
			el_id := cx.declare_compiler(f"__lho_e_{tag_n}", ety, false)
			d_el := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, el_id, el, span.clone())
			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			g_e0 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(g_e0)
			pred := cx.hir.add_node(HK_INDIRECT_CALL, TY_BOOL, g_f, cex, span.clone())
			found_v := if mname == "find" {
				cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
			} else {
				cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			}
			wrap := cx.hir.add_node(HK_NULLABLE_WRAP, opt_ty, found_v, 0, span.clone())
			set_r := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, res_id, wrap, span.clone())
			bt := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
			set_d := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, fnd_id, bt, span.clone())
			tb := cx.emit_block_expr(TY_VOID, [set_r, set_d], span.clone())
			ie := cx.hir.push_extra(tb)
			_el := cx.hir.push_extra(HIR_NONE)
			if_h := cx.hir.add_node(HK_IF, TY_VOID, pred, ie, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [d_el, if_h, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			g_r1 := cx.hir.add_node(HK_LOCAL_GET, opt_ty, res_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, opt_ty, g_r1, 0, span.clone())
			return cx.emit_block_expr(
				opt_ty,
				[d_src, d_fn, d_idx, d_len, d_res, d_fnd, wloop, fin],
				span,
			)
		}

		if mname == "flat_map" {
			out_lty := if is_fn_ty(fty) and is_list_ty(
				cx.hir.fn_sig_rets[fn_ty_idx(fty)]
			) {
				cx.hir.fn_sig_rets[fn_ty_idx(fty)]
			} else {
				rty
			}
			out_id := cx.declare_compiler(f"__lho_o_{tag_n}", out_lty, true)
			empty_o := cx.hir.add_node(HK_LIST_NEW, out_lty, 0, 0, span.clone())
			d_out := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				empty_o,
				span.clone(),
			)
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			cex := cx.hir.push_extra(1)
			_a := cx.hir.push_extra(el)
			sub_l := cx.hir.add_node(HK_INDIRECT_CALL, out_lty, g_f, cex, span.clone())
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_lty, out_id, 0, span.clone())
			ext := cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, o_addr, sub_l, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [ext, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			g_o := cx.hir.add_node(HK_LOCAL_GET, out_lty, out_id, 0, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, out_lty, g_o, 0, span.clone())
			return cx.emit_block_expr(
				out_lty,
				[d_src, d_fn, d_idx, d_len, d_out, wloop, fin],
				span,
			)
		}
	}

	if mname == "fold" and argc == 2 {
		ety := cx.list_elem(rty)
		init_h := args[0]
		fn_h := args[1]
		acc_ty := cx.hir.ty(init_h)
		fty := cx.hir.ty(fn_h)
		tag_n := cx.hir.tags.length()
		src_id := cx.declare_compiler(f"__lfl_s_{tag_n}", rty, false)
		acc_id := cx.declare_compiler(f"__lfl_a_{tag_n}", acc_ty, true)
		fn_id := cx.declare_compiler(f"__lfl_f_{tag_n}", fty, false)
		idx_id := cx.declare_compiler(f"__lfl_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__lfl_l_{tag_n}", TY_INT, false)
		d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
		d_acc := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, acc_id, init_h, span.clone())
		d_fn := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fn_id, fn_h, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		g_a0 := cx.hir.add_node(HK_LOCAL_GET, acc_ty, acc_id, 0, span.clone())
		g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
		cex := cx.hir.push_extra(2)
		_a0 := cx.hir.push_extra(g_a0)
		_a1 := cx.hir.push_extra(el)
		nxt := cx.hir.add_node(HK_INDIRECT_CALL, acc_ty, g_f, cex, span.clone())
		set_a := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, nxt, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [set_a, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_a1 := cx.hir.add_node(HK_LOCAL_GET, acc_ty, acc_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, acc_ty, g_a1, 0, span.clone())
		return cx.emit_block_expr(
			acc_ty,
			[d_src, d_acc, d_fn, d_idx, d_len, wloop, fin],
			span,
		)
	}

	if ptr_h == HIR_NONE { return HIR_NONE }

	return emit_list_mutator(cx, recv_val, ptr_h, recv_local, rty, mname, args, span)
}

fn emit_list_mutator(
	var cx Checker,
	recv_val,
	ptr_h,
	recv_local,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	// The mutators below read and write the receiver again, so they need a place: a
	// local or an address (a field or element path such as `self.items`).
	has_place := recv_local != HIR_NONE or ptr_h != HIR_NONE
	argc := args.length()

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
		if argc == 1 and has_place {
			return cx.hir.add_node(HK_LIST_SORT_CMP, TY_VOID, ptr_h, args[0], span)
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

	if mname == "insert" and argc == 2 {
		ety := cx.list_elem(rty)
		idx_h := args[0]
		val_h := coerce_expr(cx, args[1], ety, span.clone())
		hex := cx.hir.push_extra(idx_h)
		_v := cx.hir.push_extra(val_h)
		return cx.hir.add_node(HK_LIST_INSERT, TY_VOID, ptr_h, hex, span)
	}

	if mname == "replace" and argc == 2 and has_place {
		ety := cx.list_elem(rty)
		tag_n := cx.hir.tags.length()
		idx_id := cx.declare_compiler(f"__lrp_i_{tag_n}", TY_INT, false)
		old_id := cx.declare_compiler(f"__lrp_o_{tag_n}", ety, false)
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, args[0], span.clone())
		g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		old_v := cx.hir.add_node(HK_LIST_GET, ety, g_l0, g_i0, span.clone())
		d_old := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, old_id, old_v, span.clone())
		val_h := coerce_expr(cx, args[1], ety, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		hex := cx.hir.push_extra(g_i1)
		_v := cx.hir.push_extra(val_h)
		set_h := cx.hir.add_node(HK_LIST_SET, TY_VOID, ptr_h, hex, span.clone())
		g_old := cx.hir.add_node(HK_LOCAL_GET, ety, old_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, ety, g_old, 0, span.clone())
		return cx.emit_block_expr(ety, [d_idx, d_old, set_h, fin], span)
	}

	if mname == "swap" and argc == 2 and has_place {
		ety := cx.list_elem(rty)
		tag_n := cx.hir.tags.length()
		i_id := cx.declare_compiler(f"__lsw_i_{tag_n}", TY_INT, false)
		j_id := cx.declare_compiler(f"__lsw_j_{tag_n}", TY_INT, false)
		a_id := cx.declare_compiler(f"__lsw_a_{tag_n}", ety, false)
		b_id := cx.declare_compiler(f"__lsw_b_{tag_n}", ety, false)
		d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, args[0], span.clone())
		d_j := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, j_id, args[1], span.clone())
		g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
		av := cx.hir.add_node(HK_LIST_GET, ety, g_l0, g_i0, span.clone())
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, av, span.clone())
		g_l1 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_j0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
		bv := cx.hir.add_node(HK_LIST_GET, ety, g_l1, g_j0, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, bv, span.clone())
		p1 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
		g_b := cx.hir.add_node(HK_LOCAL_GET, ety, b_id, 0, span.clone())
		h1 := cx.hir.push_extra(g_i1)
		_v1 := cx.hir.push_extra(g_b)
		s1 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p1, h1, span.clone())
		p2 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_j1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
		g_a := cx.hir.add_node(HK_LOCAL_GET, ety, a_id, 0, span.clone())
		h2 := cx.hir.push_extra(g_j1)
		_v2 := cx.hir.push_extra(g_a)
		s2 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p2, h2, span.clone())
		return cx.emit_block_expr(TY_VOID, [d_i, d_j, d_a, d_b, s1, s2], span)
	}

	if mname == "reverse" and has_place {
		ety := cx.list_elem(rty)
		tag_n := cx.hir.tags.length()
		lo_id := cx.declare_compiler(f"__lrv_l_{tag_n}", TY_INT, true)
		hi_id := cx.declare_compiler(f"__lrv_h_{tag_n}", TY_INT, true)
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_lo := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lo_id, z0, span.clone())
		g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_l0, 0, span.clone())
		one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
		lm1 := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one0, span.clone())
		d_hi := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, hi_id, lm1, span.clone())
		g_lo0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, lo_id, 0, span.clone())
		g_hi0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, hi_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_lo0, g_hi0, span.clone())
		tmp_id := cx.declare_compiler(f"__lrv_t_{tag_n}", ety, false)
		g_l1 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_lo1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, lo_id, 0, span.clone())
		tv := cx.hir.add_node(HK_LIST_GET, ety, g_l1, g_lo1, span.clone())
		d_tmp := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, tmp_id, tv, span.clone())
		g_l2 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_hi1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, hi_id, 0, span.clone())
		hv := cx.hir.add_node(HK_LIST_GET, ety, g_l2, g_hi1, span.clone())
		p1 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_lo2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, lo_id, 0, span.clone())
		h1 := cx.hir.push_extra(g_lo2)
		_v1 := cx.hir.push_extra(hv)
		s1 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p1, h1, span.clone())
		p2 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_hi2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, hi_id, 0, span.clone())
		g_t := cx.hir.add_node(HK_LOCAL_GET, ety, tmp_id, 0, span.clone())
		h2 := cx.hir.push_extra(g_hi2)
		_v2 := cx.hir.push_extra(g_t)
		s2 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p2, h2, span.clone())
		g_lo3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, lo_id, 0, span.clone())
		one1 := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc_l := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_lo3, one1, span.clone())
		set_lo := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, lo_id, inc_l, span.clone())
		g_hi3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, hi_id, 0, span.clone())
		one2 := cx.emit_int_lit(TY_INT, 1, span.clone())
		dec_h := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_hi3, one2, span.clone())
		set_hi := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, hi_id, dec_h, span.clone())
		wbody := cx.emit_block_expr(
			TY_VOID,
			[d_tmp, s1, s2, set_lo, set_hi],
			span.clone(),
		)
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		return cx.emit_block_expr(TY_VOID, [d_lo, d_hi, wloop], span)
	}

	if (
		(mname == "insert" and argc == 2 or mname == "prepend" and argc == 1)
		and has_place
	) {
		ety := cx.list_elem(rty)
		idx_arg := if mname == "prepend" {
			cx.emit_int_lit(TY_INT, 0, span.clone())
		} else {
			args[0]
		}
		val_arg := coerce_expr(
			cx,
			if mname == "prepend" { args[0] } else { args[1] },
			ety,
			span.clone(),
		)
		tag_n := cx.hir.tags.length()
		pos_id := cx.declare_compiler(f"__lin_p_{tag_n}", TY_INT, false)
		val_id := cx.declare_compiler(f"__lin_v_{tag_n}", ety, false)
		k_id := cx.declare_compiler(f"__lin_k_{tag_n}", TY_INT, true)
		d_pos := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, pos_id, idx_arg, span.clone())
		d_val := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, val_id, val_arg, span.clone())
		g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_l0, 0, span.clone())
		d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, ln, span.clone())
		p0 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_v0 := cx.hir.add_node(HK_LOCAL_GET, ety, val_id, 0, span.clone())

		// The appended slot is a placeholder the shifting overwrites: the value moves
		// in at the final set, not here.
		cx.hir.cloned_nodes.append(g_v0)

		app_h := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, p0, g_v0, span.clone())
		g_k0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, k_id, 0, span.clone())
		g_p0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, pos_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_GT, TY_BOOL, g_k0, g_p0, span.clone())
		g_k1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, k_id, 0, span.clone())
		one0 := cx.emit_int_lit(TY_INT, 1, span.clone())
		km1 := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_k1, one0, span.clone())
		g_l1 := list_read(cx, recv_local, recv_val, rty, span.clone())
		prev_el := cx.hir.add_node(HK_LIST_GET, ety, g_l1, km1, span.clone())
		p1 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_k2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, k_id, 0, span.clone())
		h1 := cx.hir.push_extra(g_k2)
		_v1 := cx.hir.push_extra(prev_el)
		set_k := cx.hir.add_node(HK_LIST_SET, TY_VOID, p1, h1, span.clone())
		g_k3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, k_id, 0, span.clone())
		one1 := cx.emit_int_lit(TY_INT, 1, span.clone())
		dec_k := cx.hir.add_node(HK_SUB_CHECKED, TY_INT, g_k3, one1, span.clone())
		upd_k := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, k_id, dec_k, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [set_k, upd_k], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		p2 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_p1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, pos_id, 0, span.clone())
		g_v1 := cx.hir.add_node(HK_LOCAL_GET, ety, val_id, 0, span.clone())
		h2 := cx.hir.push_extra(g_p1)
		_v2 := cx.hir.push_extra(g_v1)
		set_p := cx.hir.add_node(HK_LIST_SET, TY_VOID, p2, h2, span.clone())
		return cx.emit_block_expr(
			TY_VOID,
			[d_pos, d_val, d_k, app_h, wloop, set_p],
			span,
		)
	}

	if mname == "truncate" and argc == 1 and has_place {
		return emit_list_truncate(cx, recv_local, recv_val, ptr_h, rty, args[0], span)
	}

	if (
		(mname == "splice" and argc == 3 or mname == "drain" and argc == 2)
		and has_place
	) {
		tag_n := cx.hir.tags.length()
		st_id := cx.declare_compiler(f"__lsp_s_{tag_n}", TY_INT, false)
		en_id := cx.declare_compiler(f"__lsp_e_{tag_n}", TY_INT, false)
		len_id := cx.declare_compiler(f"__lsp_l_{tag_n}", TY_INT, false)
		out_id := cx.declare_compiler(f"__lsp_o_{tag_n}", rty, true)
		d_st := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, st_id, args[0], span.clone())
		var en_expr = HIR_NONE

		if mname == "splice" {
			g_s_a := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
			en_expr = cx.hir.add_node(
				HK_ADD_CHECKED,
				TY_INT,
				g_s_a,
				args[1],
				span.clone(),
			)
		} else {
			en_expr = args[1]
		}

		d_en := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, en_id, en_expr, span.clone())
		g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_l0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		var stmts = [d_st, d_en, d_len]
		var ret_id UInt32 = 0

		if mname == "drain" {
			stmts.append(
				emit_drain_bounds_check(
					cx,
					st_id,
					en_id,
					len_id,
					span.clone(),
				)
			)
			ret_id = cx.declare_compiler(f"__lsp_r_{tag_n}", rty, false)

			g_lr := list_read(cx, recv_local, recv_val, rty, span.clone())
			g_sr := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
			g_er := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
			dr := emit_list_slice_copy(cx, g_lr, rty, g_sr, g_er, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					ret_id,
					dr,
					span.clone(),
				)
			)
		}

		g_l1 := list_read(cx, recv_local, recv_val, rty, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, st_id, 0, span.clone())
		head := emit_list_slice_copy(cx, g_l1, rty, z0, g_s0, span.clone())
		stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, head, span.clone()))

		if mname == "splice" {
			o_addr1 := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LIST_EXTEND,
					TY_VOID,
					o_addr1,
					args[2],
					span.clone(),
				)
			)
		}

		g_l2 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_e0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, en_id, 0, span.clone())
		g_ln := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		tail := emit_list_slice_copy(cx, g_l2, rty, g_e0, g_ln, span.clone())
		o_addr2 := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
		stmts.append(
			cx.hir.add_node(
				HK_LIST_EXTEND,
				TY_VOID,
				o_addr2,
				tail,
				span.clone(),
			)
		)

		p_clr := list_place(cx, recv_local, ptr_h, rty, span.clone())
		stmts.append(cx.hir.add_node(HK_LIST_CLEAR, TY_VOID, p_clr, 0, span.clone()))

		p_ext := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_o := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		stmts.append(cx.hir.add_node(HK_LIST_EXTEND, TY_VOID, p_ext, g_o, span.clone()))

		if mname == "drain" {
			g_ret := cx.hir.add_node(HK_LOCAL_GET, rty, ret_id, 0, span.clone())
			stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, g_ret, 0, span.clone()))
			return cx.emit_block_expr(rty, stmts, span)
		}

		return cx.emit_block_expr(TY_VOID, stmts, span)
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

		if is_nullable_ty(vt) {
			tag_n := cx.hir.tags.length()
			k_id := cx.declare_compiler(f"__mgk_{tag_n}", kt, false)
			d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kh, span.clone())
			g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			has_k := cx.hir.add_node(
				HK_MAP_CONTAINS,
				TY_BOOL,
				recv_val,
				g_k0,
				span.clone(),
			)
			g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			gh := cx.hir.add_node(HK_MAP_GET, vt, recv_val, g_k1, span.clone())
			ie := cx.hir.push_extra(gh)
			_e := cx.hir.push_extra(fh)
			if_n := cx.hir.add_node(HK_IF, vt, has_k, ie, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, vt, if_n, 0, span.clone())
			return cx.emit_block_expr(vt, [d_k, fin], span)
		}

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

	if (mname == "for_each" or mname == "all" or mname == "any") and argc == 1 {
		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		klty := cx.intern_list_ty(kt)
		tag_n := cx.hir.tags.length()
		m_id := cx.declare_compiler(f"__mho_m_{tag_n}", rty, false)
		ks_id := cx.declare_compiler(f"__mho_k_{tag_n}", klty, false)
		fn_id := cx.declare_compiler(f"__mho_f_{tag_n}", fty, false)
		idx_id := cx.declare_compiler(f"__mho_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__mho_l_{tag_n}", TY_INT, false)
		d_m := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, m_id, recv_val, span.clone())
		g_m0 := cx.hir.add_node(HK_LOCAL_GET, rty, m_id, 0, span.clone())
		ks_h := cx.hir.add_node(HK_MAP_KEYS, klty, g_m0, 0, span.clone())
		d_ks := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, ks_h, span.clone())
		d_fn := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fn_id, fn_h, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_ks0 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_ks0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())

		if mname == "for_each" {
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_ks1 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			kv := cx.hir.add_node(HK_LIST_GET, kt, g_ks1, g_i1, span.clone())
			k_id := cx.declare_compiler(f"__mho_kv_{tag_n}", kt, false)
			d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kv, span.clone())
			g_m1 := cx.hir.add_node(HK_LOCAL_GET, rty, m_id, 0, span.clone())
			g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			v_opt := cx.hir.add_node(
				HK_MAP_GET,
				make_nullable_ty(vt),
				g_m1,
				g_k0,
				span.clone(),
			)
			vv := cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, v_opt, 0, span.clone())
			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			cex := cx.hir.push_extra(2)
			_a0 := cx.hir.push_extra(g_k1)
			_a1 := cx.hir.push_extra(vv)
			call_h := cx.hir.add_node(HK_INDIRECT_CALL, TY_VOID, g_f, cex, span.clone())
			call_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [d_k, call_st, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			return cx.emit_block_expr(
				TY_VOID,
				[d_m, d_ks, d_fn, d_idx, d_len, wloop],
				span,
			)
		}

		res_id := cx.declare_compiler(f"__mho_r_{tag_n}", TY_BOOL, true)
		init_b := cx.hir.add_node(
			HK_BOOL_LIT,
			TY_BOOL,
			if mname == "all" { 1 } else { 0 },
			0,
			span.clone(),
		)
		d_res := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, init_b, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		c_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		c_cont := if mname == "all" {
			g_r0
		} else {
			cx.hir.add_node(HK_NOT, TY_BOOL, g_r0, 0, span.clone())
		}
		cond := cx.hir.add_node(HK_AND, TY_BOOL, c_lt, c_cont, span.clone())
		g_ks1 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		kv := cx.hir.add_node(HK_LIST_GET, kt, g_ks1, g_i1, span.clone())
		k_id := cx.declare_compiler(f"__mho_kv_{tag_n}", kt, false)
		d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kv, span.clone())
		g_m1 := cx.hir.add_node(HK_LOCAL_GET, rty, m_id, 0, span.clone())
		g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		v_opt := cx.hir.add_node(
			HK_MAP_GET,
			make_nullable_ty(vt),
			g_m1,
			g_k0,
			span.clone(),
		)
		vv := cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, v_opt, 0, span.clone())
		g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
		g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		cex := cx.hir.push_extra(2)
		_a0 := cx.hir.push_extra(g_k1)
		_a1 := cx.hir.push_extra(vv)
		pred := cx.hir.add_node(HK_INDIRECT_CALL, TY_BOOL, g_f, cex, span.clone())
		trig := if mname == "all" {
			cx.hir.add_node(HK_NOT, TY_BOOL, pred, 0, span.clone())
		} else {
			pred
		}
		new_b := cx.hir.add_node(
			HK_BOOL_LIT,
			TY_BOOL,
			if mname == "all" { 0 } else { 1 },
			0,
			span.clone(),
		)
		set_r := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, res_id, new_b, span.clone())
		tb := cx.emit_block_expr(TY_VOID, [set_r], span.clone())
		ie := cx.hir.push_extra(tb)
		_el := cx.hir.push_extra(HIR_NONE)
		if_h := cx.hir.add_node(HK_IF, TY_VOID, trig, ie, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [d_k, if_h, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_BOOL, g_r1, 0, span.clone())
		return cx.emit_block_expr(
			TY_BOOL,
			[d_m, d_ks, d_fn, d_idx, d_len, d_res, wloop, fin],
			span,
		)
	}

	if mname == "clear" {
		return cx.hir.add_node(HK_MAP_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	if mname == "remove" and argc == 1 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		return cx.hir.add_node(HK_MAP_REMOVE, TY_VOID, ptr_h, kh, span)
	}

	if mname == "update" and argc == 3 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		init_h := coerce_expr(cx, args[1], vt, span.clone())
		uex := cx.hir.push_extra(kh)
		_i := cx.hir.push_extra(init_h)
		_f := cx.hir.push_extra(args[2])
		return cx.hir.add_node(HK_MAP_UPDATE, TY_VOID, ptr_h, uex, span)
	}

	return HIR_NONE
}

export fn emit_set_method(
	var cx Checker,
	recv_val,
	ptr_h,
	rty UInt32,
	mname String,
	args List[UInt32],
	move span Span,
) UInt32 {
	ety := set_elem(cx, rty)
	argc := args.length()
	if mname == "length" {
		return cx.hir.add_node(HK_MAP_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := cx.hir.add_node(HK_MAP_LEN, TY_INT, recv_val, 0, span.clone())
		z := cx.emit_int_lit(TY_INT, 0, span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "clone" {
		return cx.hir.add_node(HK_MAP_CLONE, rty, recv_val, 0, span)
	}

	if mname == "values" {
		lt := cx.intern_list_ty(ety)
		return cx.hir.add_node(HK_MAP_KEYS, lt, recv_val, 0, span)
	}

	if mname == "contains" and argc == 1 {
		vh := coerce_expr(cx, args[0], ety, span.clone())
		return cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, recv_val, vh, span)
	}

	if (
		(
			mname == "union"
			or mname == "intersection"
			or mname == "difference"
			or mname == "symmetric_difference"
		)
		and argc == 1
	) {
		klty := cx.intern_list_ty(ety)
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__set_a_{tag_n}", rty, false)
		b_id := cx.declare_compiler(f"__set_b_{tag_n}", rty, false)
		out_id := cx.declare_compiler(f"__set_o_{tag_n}", rty, true)
		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, args[0], span.clone())
		var init_o = HIR_NONE

		if mname == "union" {
			__h1 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
			init_o = cx.hir.add_node(HK_MAP_CLONE, rty, __h1, 0, span.clone())
		} else {
			init_o = cx.hir.add_node(HK_MAP_NEW, rty, 0, 0, span.clone())
		}

		d_o := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, init_o, span.clone())
		var stmts = [d_a, d_b, d_o]

		if mname == "union" {
			ks_id := cx.declare_compiler(f"__set_k_{tag_n}", klty, false)
			idx_id := cx.declare_compiler(f"__set_i_{tag_n}", TY_INT, true)
			len_id := cx.declare_compiler(f"__set_l_{tag_n}", TY_INT, false)
			g_b0 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
			ks_h := cx.hir.add_node(HK_MAP_KEYS, klty, g_b0, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					ks_id,
					ks_h,
					span.clone(),
				)
			)

			__h2 := cx.emit_int_lit(TY_INT, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					idx_id,
					__h2,
					span.clone(),
				)
			)

			g_k0 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			__h3 := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_k0, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					len_id,
					__h3,
					span.clone(),
				)
			)

			__h4 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			__h5 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, __h4, __h5, span.clone())
			__h6 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			__h7 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, __h6, __h7, span.clone())
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			bt := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
			hex := cx.hir.push_extra(el)
			_v := cx.hir.push_extra(bt)
			set_h := cx.hir.add_node(HK_MAP_SET, TY_VOID, o_addr, hex, span.clone())
			__h8 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			__h9 := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, __h8, __h9, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			__h10 := cx.emit_block_expr(TY_VOID, [set_h, set_i], span.clone())
			stmts.append(cx.hir.add_node(HK_WHILE, TY_VOID, cond, __h10, span.clone()))
		} else {
			ks_id := cx.declare_compiler(f"__set_k_{tag_n}", klty, false)
			idx_id := cx.declare_compiler(f"__set_i_{tag_n}", TY_INT, true)
			len_id := cx.declare_compiler(f"__set_l_{tag_n}", TY_INT, false)
			g_a0 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
			ks_h := cx.hir.add_node(HK_MAP_KEYS, klty, g_a0, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					ks_id,
					ks_h,
					span.clone(),
				)
			)

			__h11 := cx.emit_int_lit(TY_INT, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					idx_id,
					__h11,
					span.clone(),
				)
			)

			g_k0 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			__h12 := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_k0, 0, span.clone())
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					len_id,
					__h12,
					span.clone(),
				)
			)

			__h13 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			__h14 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, __h13, __h14, span.clone())
			__h15 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			__h16 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			el := cx.hir.add_node(HK_LIST_GET, ety, __h15, __h16, span.clone())
			el_id := cx.declare_compiler(f"__set_e_{tag_n}", ety, false)
			d_el := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, el_id, el, span.clone())
			__h17 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
			__h18 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
			in_b := cx.hir.add_node(
				HK_MAP_CONTAINS,
				TY_BOOL,
				__h17,
				__h18,
				span.clone(),
			)
			keep := if mname == "intersection" {
				in_b
			} else {
				cx.hir.add_node(HK_NOT, TY_BOOL, in_b, 0, span.clone())
			}
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			bt := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
			__h19 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
			hex := cx.hir.push_extra(__h19)
			_v := cx.hir.push_extra(bt)
			set_h := cx.hir.add_node(HK_MAP_SET, TY_VOID, o_addr, hex, span.clone())
			__h20 := cx.emit_block_expr(TY_VOID, [set_h], span.clone())
			ie := cx.hir.push_extra(__h20)
			_el := cx.hir.push_extra(HIR_NONE)
			if_h := cx.hir.add_node(HK_IF, TY_VOID, keep, ie, span.clone())
			__h21 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			__h22 := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, __h21, __h22, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			__h23 := cx.emit_block_expr(TY_VOID, [d_el, if_h, set_i], span.clone())
			stmts.append(cx.hir.add_node(HK_WHILE, TY_VOID, cond, __h23, span.clone()))

			if mname == "symmetric_difference" {
				ks2_id := cx.declare_compiler(f"__set_k2_{tag_n}", klty, false)
				idx2_id := cx.declare_compiler(f"__set_i2_{tag_n}", TY_INT, true)
				len2_id := cx.declare_compiler(f"__set_l2_{tag_n}", TY_INT, false)
				__h24 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
				ks2_h := cx.hir.add_node(HK_MAP_KEYS, klty, __h24, 0, span.clone())
				stmts.append(
					cx.hir.add_node(
						HK_LOCAL_DEF,
						TY_VOID,
						ks2_id,
						ks2_h,
						span.clone(),
					)
				)

				__h25 := cx.emit_int_lit(TY_INT, 0, span.clone())
				stmts.append(
					cx.hir.add_node(
						HK_LOCAL_DEF,
						TY_VOID,
						idx2_id,
						__h25,
						span.clone(),
					)
				)

				__h26 := cx.hir.add_node(HK_LOCAL_GET, klty, ks2_id, 0, span.clone())
				__h27 := cx.hir.add_node(HK_LIST_LEN, TY_INT, __h26, 0, span.clone())
				stmts.append(
					cx.hir.add_node(
						HK_LOCAL_DEF,
						TY_VOID,
						len2_id,
						__h27,
						span.clone(),
					)
				)

				__h28 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx2_id, 0, span.clone())
				__h29 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len2_id, 0, span.clone())
				cond2 := cx.hir.add_node(HK_CMP_LT, TY_BOOL, __h28, __h29, span.clone())
				__h30 := cx.hir.add_node(HK_LOCAL_GET, klty, ks2_id, 0, span.clone())
				__h31 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx2_id, 0, span.clone())
				el2 := cx.hir.add_node(HK_LIST_GET, ety, __h30, __h31, span.clone())
				el2_id := cx.declare_compiler(f"__set_e2_{tag_n}", ety, false)
				d_el2 := cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					el2_id,
					el2,
					span.clone(),
				)
				__h32 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
				__h33 := cx.hir.add_node(HK_LOCAL_GET, ety, el2_id, 0, span.clone())
				in_a := cx.hir.add_node(
					HK_MAP_CONTAINS,
					TY_BOOL,
					__h32,
					__h33,
					span.clone(),
				)
				keep2 := cx.hir.add_node(HK_NOT, TY_BOOL, in_a, 0, span.clone())
				o_addr2 := cx.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
				bt2 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
				__h34 := cx.hir.add_node(HK_LOCAL_GET, ety, el2_id, 0, span.clone())
				hex2 := cx.hir.push_extra(__h34)
				_v2 := cx.hir.push_extra(bt2)
				set_h2 := cx.hir.add_node(
					HK_MAP_SET,
					TY_VOID,
					o_addr2,
					hex2,
					span.clone(),
				)
				__h35 := cx.emit_block_expr(TY_VOID, [set_h2], span.clone())
				ie2 := cx.hir.push_extra(__h35)
				_el2 := cx.hir.push_extra(HIR_NONE)
				if_h2 := cx.hir.add_node(HK_IF, TY_VOID, keep2, ie2, span.clone())
				__h36 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx2_id, 0, span.clone())
				__h37 := cx.emit_int_lit(TY_INT, 1, span.clone())
				inc2 := cx.hir.add_node(
					HK_ADD_CHECKED,
					TY_INT,
					__h36,
					__h37,
					span.clone(),
				)
				set_i2 := cx.hir.add_node(
					HK_LOCAL_SET,
					TY_VOID,
					idx2_id,
					inc2,
					span.clone(),
				)
				__h38 := cx.emit_block_expr(
					TY_VOID,
					[d_el2, if_h2, set_i2],
					span.clone(),
				)
				stmts.append(
					cx.hir.add_node(
						HK_WHILE,
						TY_VOID,
						cond2,
						__h38,
						span.clone(),
					)
				)
			}
		}

		g_o := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, g_o, 0, span.clone()))
		return cx.emit_block_expr(rty, stmts, span)
	}

	if (
		(
			mname == "is_subset_of"
			or mname == "is_superset_of"
			or mname == "is_disjoint_from"
		)
		and argc == 1
	) {
		klty := cx.intern_list_ty(ety)
		tag_n := cx.hir.tags.length()
		src_v := if mname == "is_superset_of" { args[0] } else { recv_val }
		chk_v := if mname == "is_superset_of" { recv_val } else { args[0] }
		chk_id := cx.declare_compiler(f"__set_c_{tag_n}", rty, false)
		ks_id := cx.declare_compiler(f"__set_k_{tag_n}", klty, false)
		idx_id := cx.declare_compiler(f"__set_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__set_l_{tag_n}", TY_INT, false)
		res_id := cx.declare_compiler(f"__set_r_{tag_n}", TY_BOOL, true)
		d_chk := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, chk_id, chk_v, span.clone())
		ks_h := cx.hir.add_node(HK_MAP_KEYS, klty, src_v, 0, span.clone())
		d_ks := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, ks_h, span.clone())
		__h39 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, __h39, span.clone())
		__h40 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		__h41 := cx.hir.add_node(HK_LIST_LEN, TY_INT, __h40, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, __h41, span.clone())
		__h42 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		d_res := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, __h42, span.clone())
		__h43 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		__h44 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		c_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, __h43, __h44, span.clone())
		__h45 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		cond := cx.hir.add_node(HK_AND, TY_BOOL, c_lt, __h45, span.clone())
		__h46 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		__h47 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, __h46, __h47, span.clone())
		__h48 := cx.hir.add_node(HK_LOCAL_GET, rty, chk_id, 0, span.clone())
		in_c := cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, __h48, el, span.clone())
		fail_c := if mname == "is_disjoint_from" {
			in_c
		} else {
			cx.hir.add_node(HK_NOT, TY_BOOL, in_c, 0, span.clone())
		}
		__h49 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		set_r := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, res_id, __h49, span.clone())
		__h50 := cx.emit_block_expr(TY_VOID, [set_r], span.clone())
		ie := cx.hir.push_extra(__h50)
		_el := cx.hir.push_extra(HIR_NONE)
		if_h := cx.hir.add_node(HK_IF, TY_VOID, fail_c, ie, span.clone())
		__h51 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		__h52 := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, __h51, __h52, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		__h53 := cx.emit_block_expr(TY_VOID, [if_h, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, __h53, span.clone())
		__h54 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_BOOL, __h54, 0, span.clone())
		return cx.emit_block_expr(
			TY_BOOL,
			[d_chk, d_ks, d_idx, d_len, d_res, wloop, fin],
			span,
		)
	}

	if (
		(
			mname == "for_each"
			or mname == "map"
			or mname == "filter"
			or mname == "any"
			or mname == "all"
		)
		and argc == 1
	) {
		klty := cx.intern_list_ty(ety)
		ks_h := cx.hir.add_node(HK_MAP_KEYS, klty, recv_val, 0, span.clone())
		if mname == "for_each" or mname == "any" or mname == "all" {
			return emit_list_method(
				cx,
				ks_h,
				HIR_NONE,
				HIR_NONE,
				klty,
				mname,
				args,
				span,
			)
		}

		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		out_et := if mname == "map" and is_fn_ty(fty) {
			cx.hir.fn_sig_rets[fn_ty_idx(fty)]
		} else {
			ety
		}
		out_sty := if mname == "map" { intern_set_ty(cx, out_et) } else { rty }
		tag_n := cx.hir.tags.length()
		ks_id := cx.declare_compiler(f"__set_k_{tag_n}", klty, false)
		fn_id := cx.declare_compiler(f"__set_f_{tag_n}", fty, false)
		out_id := cx.declare_compiler(f"__set_o_{tag_n}", out_sty, true)
		idx_id := cx.declare_compiler(f"__set_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__set_l_{tag_n}", TY_INT, false)
		d_ks := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, ks_h, span.clone())
		d_fn := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fn_id, fn_h, span.clone())
		__h55 := cx.hir.add_node(HK_MAP_NEW, out_sty, 0, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, __h55, span.clone())
		__h56 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, __h56, span.clone())
		__h57 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		__h58 := cx.hir.add_node(HK_LIST_LEN, TY_INT, __h57, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, __h58, span.clone())
		__h59 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		__h60 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, __h59, __h60, span.clone())
		__h61 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		__h62 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, __h61, __h62, span.clone())
		el_id := cx.declare_compiler(f"__set_e_{tag_n}", ety, false)
		d_el := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, el_id, el, span.clone())
		cex := cx.hir.push_extra(1)
		__h63 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
		_a := cx.hir.push_extra(__h63)
		call_ty := if mname == "map" { out_et } else { TY_BOOL }
		__h64 := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
		call_v := cx.hir.add_node(HK_INDIRECT_CALL, call_ty, __h64, cex, span.clone())
		var step_h = HIR_NONE

		if mname == "map" {
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_sty, out_id, 0, span.clone())
			hex := cx.hir.push_extra(call_v)
			__h65 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
			_v := cx.hir.push_extra(__h65)
			step_h = cx.hir.add_node(HK_MAP_SET, TY_VOID, o_addr, hex, span.clone())
		} else {
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_sty, out_id, 0, span.clone())
			__h66 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
			hex := cx.hir.push_extra(__h66)
			__h67 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
			_v := cx.hir.push_extra(__h67)
			set_h := cx.hir.add_node(HK_MAP_SET, TY_VOID, o_addr, hex, span.clone())
			__h68 := cx.emit_block_expr(TY_VOID, [set_h], span.clone())
			ie := cx.hir.push_extra(__h68)
			_el := cx.hir.push_extra(HIR_NONE)
			step_h = cx.hir.add_node(HK_IF, TY_VOID, call_v, ie, span.clone())
		}

		__h69 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		__h70 := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, __h69, __h70, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		__h71 := cx.emit_block_expr(TY_VOID, [d_el, step_h, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, __h71, span.clone())
		__h72 := cx.hir.add_node(HK_LOCAL_GET, out_sty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, out_sty, __h72, 0, span.clone())
		return cx.emit_block_expr(
			out_sty,
			[d_ks, d_fn, d_out, d_idx, d_len, wloop, fin],
			span,
		)
	}

	if ptr_h == HIR_NONE { return HIR_NONE }

	if mname == "add" and argc == 1 {
		vh := coerce_expr(cx, args[0], ety, span.clone())
		bt := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		hex := cx.hir.push_extra(vh)
		_v := cx.hir.push_extra(bt)
		return cx.hir.add_node(HK_MAP_SET, TY_VOID, ptr_h, hex, span)
	}

	if mname == "remove" and argc == 1 {
		vh := coerce_expr(cx, args[0], ety, span.clone())
		return cx.hir.add_node(HK_MAP_REMOVE, TY_VOID, ptr_h, vh, span)
	}

	if mname == "clear" {
		return cx.hir.add_node(HK_MAP_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	return HIR_NONE
}

fn int_bit_width(ty UInt32) Int {
	if ty == TY_INT8 or ty == TY_UINT8 { return 8 }
	if ty == TY_INT16 or ty == TY_UINT16 { return 16 }
	if ty == TY_INT32 or ty == TY_UINT32 { return 32 }

	return 64
}

fn int_conv_always_fits(rty, target_ty UInt32) Bool {
	if rty == target_ty { return true }

	ru := is_unsigned_int(rty)
	tu := is_unsigned_int(target_ty)
	rw := int_bit_width(rty)
	tw := int_bit_width(target_ty)
	if ru == tu { return rw <= tw }
	if ru and not tu { return rw < tw }

	return false
}

fn emit_checked_int_narrow(
	var cx Checker,
	recv_val,
	rty,
	target_ty UInt32,
	move span Span,
) UInt32 {
	if int_conv_always_fits(rty, target_ty) {
		return cx.hir.add_node(HK_CAST, target_ty, recv_val, 0, span)
	}

	res_ty := make_nullable_ty(target_ty)
	if target_ty == TY_UINT32 and (rty == TY_INT or rty == TY_UINT64) {
		return cx.hir.add_node(HK_INT_TO_U32, res_ty, recv_val, 0, span)
	}

	tag_n := cx.hir.tags.length()
	v_id := cx.declare_compiler(f"__nw_{tag_n}", rty, false)
	d_v := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, recv_val, span.clone())
	g_v := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
	var cond = HIR_NONE

	if rty == TY_UINT64 {
		hi := if target_ty == TY_INT {
			9223372036854775807
		} else if target_ty == TY_INT32 {
			2147483647
		} else if target_ty == TY_INT16 {
			32767
		} else if target_ty == TY_INT8 {
			127
		} else if target_ty == TY_UINT16 {
			65535
		} else {
			255
		}
		hi_lit := cx.emit_int_lit(TY_UINT64, hi, span.clone())
		cond = cx.hir.add_node(HK_CMP_LE, TY_BOOL, g_v, hi_lit, span.clone())
	} else {
		iv := if rty == TY_INT {
			g_v
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, g_v, 0, span.clone())
		}

		if target_ty == TY_UINT64 {
			z := cx.emit_int_lit(TY_INT, 0, span.clone())
			cond = cx.hir.add_node(HK_CMP_GE, TY_BOOL, iv, z, span.clone())
		} else {
			lo := if target_ty == TY_INT8 {
				-128
			} else if target_ty == TY_INT16 {
				-32768
			} else if target_ty == TY_INT32 {
				-2147483648
			} else {
				0
			}
			hi := if target_ty == TY_INT8 {
				127
			} else if target_ty == TY_INT16 {
				32767
			} else if target_ty == TY_INT32 {
				2147483647
			} else if target_ty == TY_UINT8 {
				255
			} else if target_ty == TY_UINT16 {
				65535
			} else {
				4294967295
			}

			if is_unsigned_int(rty) {
				hi_lit := cx.emit_int_lit(TY_INT, hi, span.clone())
				cond = cx.hir.add_node(HK_CMP_LE, TY_BOOL, iv, hi_lit, span.clone())
			} else {
				g_v1 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
				iv2 := if rty == TY_INT {
					g_v1
				} else {
					cx.hir.add_node(HK_CAST, TY_INT, g_v1, 0, span.clone())
				}
				lo_lit := cx.emit_int_lit(TY_INT, lo, span.clone())
				hi_lit := cx.emit_int_lit(TY_INT, hi, span.clone())
				c_lo := cx.hir.add_node(HK_CMP_GE, TY_BOOL, iv, lo_lit, span.clone())
				c_hi := cx.hir.add_node(HK_CMP_LE, TY_BOOL, iv2, hi_lit, span.clone())
				cond = cx.hir.add_node(HK_AND, TY_BOOL, c_lo, c_hi, span.clone())
			}
		}
	}

	g_v2 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
	casted := cx.hir.add_node(HK_CAST, target_ty, g_v2, 0, span.clone())
	wrapped := cx.hir.add_node(HK_NULLABLE_WRAP, res_ty, casted, 0, span.clone())
	null_h := cx.hir.add_node(HK_NULL, res_ty, 0, 0, span.clone())
	iex := cx.hir.push_extra(wrapped)
	_e := cx.hir.push_extra(null_h)
	if_h := cx.hir.add_node(HK_IF, res_ty, cond, iex, span.clone())
	return cx.emit_block_expr(res_ty, [d_v, if_h], span)
}

// The exactly equal Decimal: an unsigned 64-bit value keeps its range, every other
// integer widens to Int first.
fn emit_int_to_decimal(var cx Checker, recv_val, rty UInt32, move span Span) UInt32 {
	dty := cx.intrinsic_type_ids.get("Decimal") or TY_ERROR
	if rty == TY_UINT64 {
		return cx.extern_runtime_call(
			"msstd_decimal_from_uint",
			[TY_UINT64],
			dty,
			[recv_val],
			span,
		)
	}

	wide := if rty == TY_INT {
		recv_val
	} else {
		cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
	}
	return cx.extern_runtime_call("msstd_decimal_from_int", [TY_INT], dty, [wide], span)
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
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT, span)
	}
	if mname == "to_int8" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT8, span)
	}
	if mname == "to_int16" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT16, span)
	}
	if mname == "to_int32" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT32, span)
	}
	if mname == "to_uint8" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT8, span)
	}
	if mname == "to_uint16" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT16, span)
	}
	if mname == "to_uint32" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT32, span)
	}
	if mname == "to_uint64" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT64, span)
	}
	if mname == "to_float" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
	}
	if mname == "to_decimal" {
		return emit_int_to_decimal(cx, recv_val, rty, span)
	}

	if (mname == "min" or mname == "max") and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__imn_a_{tag_n}", rty, false)
		b_id := cx.declare_compiler(f"__imn_b_{tag_n}", rty, false)
		da := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		db := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, other, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		var cmp_op = HK_CMP_GT
		if mname == "min" { cmp_op = HK_CMP_LT }

		cond := cx.hir.add_node(cmp_op, TY_BOOL, ga0, gb0, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ie := cx.hir.push_extra(ga1)
		_e := cx.hir.push_extra(gb1)
		res := cx.hir.add_node(HK_IF, rty, cond, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [da, db, fin], span)
	}

	if mname == "to_float32" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT32, recv_val, 0, span)
	}

	if mname == "to_string" {
		if rty == TY_UINT64 {
			iv := cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
			return cx.extern_runtime_call(
				"msrt_uint64_to_string",
				[TY_INT],
				TY_STRING,
				[iv],
				span,
			)
		}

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
		sym := if rty == TY_UINT64 { "msrt_uint64_to_hex" } else { "msrt_int_to_hex" }
		return cx.extern_runtime_call(sym, [TY_INT], TY_STRING, [iv], span)
	}

	if mname == "to_binary" {
		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		sym := if rty == TY_UINT64 {
			"msrt_uint64_to_binary"
		} else {
			"msrt_int_to_binary"
		}
		return cx.extern_runtime_call(sym, [TY_INT], TY_STRING, [iv], span)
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

	if mname == "truncate_to_int" {
		fv := if rty == TY_FLOAT64 {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span.clone())
		}
		return cx.extern_runtime_call(
			"msrt_float_truncate_to_int",
			[TY_FLOAT64],
			make_nullable_ty(TY_INT),
			[fv],
			span,
		)
	}

	if mname == "to_int" {
		return cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span)
	}

	if (mname == "min" or mname == "max") and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__fmn_a_{tag_n}", rty, false)
		b_id := cx.declare_compiler(f"__fmn_b_{tag_n}", rty, false)
		da := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		db := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, other, span.clone())
		var cmp_op = HK_CMP_GT
		var nan_id = b_id

		if mname == "min" {
			cmp_op = HK_CMP_LT
			nan_id = a_id
		}

		gn0 := cx.hir.add_node(HK_LOCAL_GET, rty, nan_id, 0, span.clone())
		gn1 := cx.hir.add_node(HK_LOCAL_GET, rty, nan_id, 0, span.clone())
		is_nan := cx.hir.add_node(HK_CMP_NE, TY_BOOL, gn0, gn1, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		cmp_ba := cx.hir.add_node(cmp_op, TY_BOOL, gb0, ga0, span.clone())
		cond := cx.hir.add_node(HK_OR, TY_BOOL, is_nan, cmp_ba, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		ie := cx.hir.push_extra(gb1)
		_e := cx.hir.push_extra(ga1)
		res := cx.hir.add_node(HK_IF, rty, cond, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [da, db, fin], span)
	}

	if mname == "to_float" or mname == "to_float64" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
	}

	if mname == "to_float32" {
		if rty == TY_FLOAT32 { return recv_val }
		return cx.extern_runtime_call(
			"msrt_float_to_float32",
			[TY_FLOAT64],
			make_nullable_ty(TY_FLOAT32),
			[recv_val],
			span,
		)
	}

	if (
		(
			mname == "to_fixed"
			or mname == "to_precision"
			or mname == "to_exponential"
		)
		and args.length() == 1
	) {
		fv := if rty == TY_FLOAT64 {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span.clone())
		}
		sym := f"msrt_float_{mname}"
		return cx.extern_runtime_call(
			sym,
			[TY_FLOAT64, TY_INT],
			TY_STRING,
			[fv, args[0]],
			span,
		)
	}

	if mname == "abs" {
		z0 := cx.emit_float_lit(rty, "0.0", span.clone())
		z1 := cx.emit_float_lit(rty, "0.0", span.clone())
		z2 := cx.emit_float_lit(rty, "0.0", span.clone())
		is_z := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, recv_val, z0, span.clone())
		is_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z1, span.clone())
		neg := cx.hir.add_node(HK_NEG_CHECKED, rty, recv_val, 0, span.clone())
		iex1 := cx.hir.push_extra(neg)
		_e1 := cx.hir.push_extra(recv_val)
		nz := cx.hir.add_node(HK_IF, rty, is_lt, iex1, span.clone())
		iex0 := cx.hir.push_extra(z2)
		_e0 := cx.hir.push_extra(nz)
		return cx.hir.add_node(HK_IF, rty, is_z, iex0, span)
	}

	if mname == "sign" {
		z0 := cx.emit_float_lit(rty, "0.0", span.clone())
		z1 := cx.emit_float_lit(rty, "0.0", span.clone())
		pos1 := cx.emit_float_lit(rty, "1.0", span.clone())
		neg1 := cx.emit_float_lit(rty, "-1.0", span.clone())
		is_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z0, span.clone())
		is_gt := cx.hir.add_node(HK_CMP_GT, TY_BOOL, recv_val, z1, span.clone())
		iex1 := cx.hir.push_extra(pos1)
		_e1 := cx.hir.push_extra(recv_val)
		ge := cx.hir.add_node(HK_IF, rty, is_gt, iex1, span.clone())
		iex0 := cx.hir.push_extra(neg1)
		_e0 := cx.hir.push_extra(ge)
		return cx.hir.add_node(HK_IF, rty, is_lt, iex0, span)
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

fn emit_result_get(var cx Checker, recv_val, rty UInt32, move span Span) UInt32 {
	ok_ty := cx.result_ok(rty)
	err_ty := cx.result_err(rty)
	tag_n := cx.hir.tags.length()
	r_id := cx.declare_compiler(f"__rg_r_{tag_n}", rty, false)
	d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
	g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
	is_ok := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
	is_err := cx.hir.add_node(HK_NOT, TY_BOOL, is_ok, 0, span.clone())
	g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
	err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r1, 0, span.clone())
	err_s := emit_to_string(cx, err_v, err_ty, span.clone())
	m0 := cx.emit_str_lit("called Result.get() on error: ", span.clone())
	m1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m0, err_s, span.clone())
	m2 := cx.emit_str_lit("; check is_ok first, or use get_or(default)", span.clone())
	msg := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m1, m2, span.clone())
	panic_h := cx.panic_call(msg, span.clone())
	pex := cx.hir.push_extra(panic_h)
	_pe := cx.hir.push_extra(HIR_NONE)
	chk := cx.hir.add_node(HK_IF, TY_VOID, is_err, pex, span.clone())
	g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
	unw := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r2, 0, span.clone())
	return cx.emit_block_expr(ok_ty, [d_r, chk, unw], span)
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
		return emit_result_get(cx, recv_val, rty, span)
	}
	if mname == "err" {
		return cx.hir.add_node(HK_RES_UNWRAP_ERR, cx.result_err(rty), recv_val, 0, span)
	}

	if mname == "to_optional" {
		ok_ty := cx.result_ok(rty)
		opt_ty := make_nullable_ty(ok_ty)
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__ro_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		unw := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
		wrap := cx.hir.add_node(HK_NULLABLE_WRAP, opt_ty, unw, 0, span.clone())
		nil_h := cx.hir.add_node(HK_NULL, opt_ty, 0, 0, span.clone())
		iex := cx.hir.push_extra(wrap)
		_e := cx.hir.push_extra(nil_h)
		if_h := cx.hir.add_node(HK_IF, opt_ty, cond, iex, span.clone())
		return cx.emit_block_expr(opt_ty, [d_r, if_h], span)
	}

	if mname == "get_or" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		fb := coerce_expr(cx, args[0], ok_ty, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, ok_ty, recv_val, fb, span)
	}

	if mname == "get_or_else" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		err_ty := cx.result_err(rty)
		fn_h := args[0]
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__rge_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		ok_v := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		fty := cx.hir.ty(fn_h)
		argc_f := if is_fn_ty(fty) {
			cx.hir.fn_sig_params[fn_ty_idx(fty)].length()
		} else {
			0
		}
		cex := cx.hir.push_extra(argc_f.to_uint32() or 0)
		if argc_f >= 1 { _a := cx.hir.push_extra(err_v) }

		call_h := cx.hir.add_node(HK_INDIRECT_CALL, ok_ty, fn_h, cex, span.clone())
		iex := cx.hir.push_extra(ok_v)
		_e := cx.hir.push_extra(call_h)
		if_h := cx.hir.add_node(HK_IF, ok_ty, cond, iex, span.clone())
		return cx.emit_block_expr(ok_ty, [d_r, if_h], span)
	}

	if mname == "map" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		err_ty := cx.result_err(rty)
		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		out_ok := if is_fn_ty(fty) { cx.hir.fn_sig_rets[fn_ty_idx(fty)] } else { ok_ty }
		out_rty := cx.intern_result_ty(out_ok, err_ty)
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__rmap_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		ok_v := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
		cex := cx.hir.push_extra(1)
		_a := cx.hir.push_extra(ok_v)
		mapped := cx.hir.add_node(HK_INDIRECT_CALL, out_ok, fn_h, cex, span.clone())
		ok_res := cx.hir.add_node(HK_RES_OK, out_rty, mapped, 0, span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		err_res := cx.hir.add_node(HK_RES_ERR, out_rty, err_v, 0, span.clone())
		iex := cx.hir.push_extra(ok_res)
		_e := cx.hir.push_extra(err_res)
		if_h := cx.hir.add_node(HK_IF, out_rty, cond, iex, span.clone())
		return cx.emit_block_expr(out_rty, [d_r, if_h], span)
	}

	if mname == "map_error" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		err_ty := cx.result_err(rty)
		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		out_err := if is_fn_ty(fty) { cx.hir.fn_sig_rets[fn_ty_idx(fty)] } else { err_ty }
		out_rty := cx.intern_result_ty(ok_ty, out_err)
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__rme_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		ok_v := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
		ok_res := cx.hir.add_node(HK_RES_OK, out_rty, ok_v, 0, span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		cex := cx.hir.push_extra(1)
		_a := cx.hir.push_extra(err_v)
		mapped_e := cx.hir.add_node(HK_INDIRECT_CALL, out_err, fn_h, cex, span.clone())
		err_res := cx.hir.add_node(HK_RES_ERR, out_rty, mapped_e, 0, span.clone())
		iex := cx.hir.push_extra(ok_res)
		_e := cx.hir.push_extra(err_res)
		if_h := cx.hir.add_node(HK_IF, out_rty, cond, iex, span.clone())
		return cx.emit_block_expr(out_rty, [d_r, if_h], span)
	}

	if mname == "and_then" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		err_ty := cx.result_err(rty)
		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		out_rty := if is_fn_ty(fty) and is_result_ty(cx.hir.fn_sig_rets[fn_ty_idx(fty)]) {
			cx.hir.fn_sig_rets[fn_ty_idx(fty)]
		} else {
			rty
		}
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__rat_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		ok_v := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, span.clone())
		cex := cx.hir.push_extra(1)
		_a := cx.hir.push_extra(ok_v)
		next_r := cx.hir.add_node(HK_INDIRECT_CALL, out_rty, fn_h, cex, span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		err_res := cx.hir.add_node(HK_RES_ERR, out_rty, err_v, 0, span.clone())
		iex := cx.hir.push_extra(next_r)
		_e := cx.hir.push_extra(err_res)
		if_h := cx.hir.add_node(HK_IF, out_rty, cond, iex, span.clone())
		return cx.emit_block_expr(out_rty, [d_r, if_h], span)
	}

	if mname == "or_else" and args.length() == 1 {
		err_ty := cx.result_err(rty)
		fn_h := args[0]
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__roe_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		fty := cx.hir.ty(fn_h)
		argc_f := if is_fn_ty(fty) {
			cx.hir.fn_sig_params[fn_ty_idx(fty)].length()
		} else {
			0
		}
		cex := cx.hir.push_extra(argc_f.to_uint32() or 0)
		if argc_f >= 1 { _a := cx.hir.push_extra(err_v) }

		alt_r := cx.hir.add_node(HK_INDIRECT_CALL, rty, fn_h, cex, span.clone())
		iex := cx.hir.push_extra(g_r1)
		_e := cx.hir.push_extra(alt_r)
		if_h := cx.hir.add_node(HK_IF, rty, cond, iex, span.clone())
		return cx.emit_block_expr(rty, [d_r, if_h], span)
	}

	return HIR_NONE
}

// Whether `ty` is a runtime object the program holds as one word (BigInt), whose
// operators are calls of its own methods.
export fn is_word_ty(cx Checker, ty UInt32) Bool {
	return is_struct_ty(ty) and cx.hir.structs[struct_idx(ty)].is_word
}

// `-value` on a word type: the runtime's `negate`, or `HIR_NONE` when the type has none.
export fn emit_word_negate(var cx Checker, operand, ty UInt32, move span Span) UInt32 {
	name := f"msstd_{declared_name(cx.hir.structs[struct_idx(ty)].name).lower()}_negate"
	if not has_native(cx, name) { return HIR_NONE }

	return cx.extern_runtime_call(name, [ty], ty, [operand], span)
}

// Whether the runtime has a native called `name`.
fn has_native(var cx Checker, name String) Bool => cx.has_native(name)

// `left op right` on a word type, as C lowers it: the runtime's `msstd_<type>_<word>`,
// or the word a type without it has instead. A comparison reads `compare` against
// zero. `/` and `%` are `quotient` and `modulo`, which fault on a zero divisor.
fn emit_word_op(var cx Checker, op, lhs, rhs, ty UInt32, move span Span) UInt32 {
	var word = ""
	var fallback = ""

	if op == BOP_ADD {
		word = "add"
	} else if op == BOP_SUB {
		word = "subtract"
	} else if op == BOP_MUL {
		word = "multiply"
	} else if op == BOP_DIV {
		word = "quotient"
		fallback = "divide"
	} else if op == BOP_MOD {
		word = "modulo"
		fallback = "remainder"
	} else if op == BOP_EQ or op == BOP_NE {
		word = "equal"
		fallback = "compare"
	} else {
		word = "compare"
	}

	prefix := f"msstd_{declared_name(cx.hir.structs[struct_idx(ty)].name).lower()}_"
	if not has_native(cx, f"{prefix}{word}") { word = fallback }
	if word.is_empty() or not has_native(cx, f"{prefix}{word}") { return HIR_NONE }

	arith := (
		op == BOP_ADD
		or op == BOP_SUB
		or op == BOP_MUL
		or op == BOP_DIV
		or op == BOP_MOD
	)
	rty := if arith {
		ty
	} else if word == "equal" {
		TY_BOOL
	} else {
		TY_INT
	}
	call := cx.extern_runtime_call(
		f"{prefix}{word}",
		[ty, ty],
		rty,
		[lhs, rhs],
		span.clone(),
	)
	if arith { return call }

	if word == "equal" {
		if op == BOP_EQ { return call }
		return cx.hir.add_node(HK_NOT, TY_BOOL, call, 0, span)
	}

	var hk = HK_CMP_GE

	if op == BOP_EQ {
		hk = HK_CMP_EQ
	} else if op == BOP_NE {
		hk = HK_CMP_NE
	} else if op == BOP_LT {
		hk = HK_CMP_LT
	} else if op == BOP_LE {
		hk = HK_CMP_LE
	} else if op == BOP_GT {
		hk = HK_CMP_GT
	}

	zero := cx.emit_int_lit(TY_INT, 0, span.clone())
	return cx.hir.add_node(hk, TY_BOOL, call, zero, span)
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
		if rty_raw == lty_raw or rty_raw == TY_NULL {
			tag_n := cx.hir.tags.length()
			t_id := cx.declare_compiler(f"__nor_{tag_n}", lty_raw, false)
			d_t := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, t_id, lhs_raw, span.clone())
			g_t0 := cx.hir.add_node(HK_LOCAL_GET, lty_raw, t_id, 0, span.clone())
			g_t1 := cx.hir.add_node(HK_LOCAL_GET, lty_raw, t_id, 0, span.clone())
			cond := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, g_t0, 0, span.clone())
			rhs := coerce_expr(cx, rhs_raw, lty_raw, span.clone())
			iex := cx.hir.push_extra(g_t1)
			_e := cx.hir.push_extra(rhs)
			if_h := cx.hir.add_node(HK_IF, lty_raw, cond, iex, span.clone())
			return cx.emit_block_expr(lty_raw, [d_t, if_h], span)
		}

		inner := nullable_inner(lty_raw)
		rhs := coerce_expr(cx, rhs_raw, inner, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_OR and is_result_ty(lty_raw) {
		inner := cx.result_ok(lty_raw)
		rhs := coerce_expr(cx, rhs_raw, inner, span.clone())
		return cx.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_AND or op == BOP_OR {
		report_logical_operands(cx, op, lhs_raw, rty_raw, span.clone())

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
		out_id := cx.declare_compiler(f"__rg_o_{tag_n}", lty, true)
		idx_id := cx.declare_compiler(f"__rg_i_{tag_n}", TY_INT, true)
		end_id := cx.declare_compiler(f"__rg_e_{tag_n}", TY_INT, false)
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

	var lty = cx.hir.ty(lhs)
	var rty = cx.hir.ty(rhs)

	if is_word_ty(cx, lty) and lty == rty {
		word := emit_word_op(cx, op, lhs, rhs, lty, span.clone())
		if word != HIR_NONE { return word }
	}

	if report_operand_mismatch(cx, op, lty, rty, span.clone()) {
		is_cmp := (
			op == BOP_EQ
			or op == BOP_NE
			or op == BOP_LT
			or op == BOP_LE
			or op == BOP_GT
			or op == BOP_GE
		)
		return cx.hir.add_node(
			HK_CMP_EQ,
			if is_cmp { TY_BOOL } else { TY_ERROR },
			lhs,
			rhs,
			span,
		)
	}

	if op == BOP_EQ or op == BOP_NE {
		if is_nullable_ty(lty) and nullable_inner(lty) == rty {
			rhs = coerce_expr(cx, rhs, lty, span.clone())
			rty = lty
		} else if is_nullable_ty(rty) and nullable_inner(rty) == lty {
			lhs = coerce_expr(cx, lhs, rty, span.clone())
			lty = rty
		}

		if not cx.has_error_ty(lty) and not cx.has_error_ty(rty) and lty != rty {
			cx.report(
				span.clone(),
				"MS3000",
				f"cannot compare {type_show(cx.hir, lty)} and {type_show(cx.hir, rty)}",
			)
		}

		if (
			is_list_ty(lty)
			or is_map_ty(lty)
			or is_set_ty(lty)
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

		var eq_hk = HK_CMP_NE
		if op == BOP_EQ { eq_hk = HK_CMP_EQ }
		return cx.hir.add_node(eq_hk, TY_BOOL, lhs, rhs, span)
	}

	if op == BOP_LT or op == BOP_LE or op == BOP_GT or op == BOP_GE {
		ok_ord := (
			(is_int_type(lty) and is_int_type(rty))
			or (is_float_type(lty) and is_float_type(rty))
			or (lty == TY_STRING and rty == TY_STRING)
		)

		if not cx.has_error_ty(lty) and not cx.has_error_ty(rty) and not ok_ord {
			shown := type_show(cx.hir, lty)
			own := is_struct_ty(lty) or is_enum_ty(lty)
			why := if own {
				f"{shown} has no order; compare a field that has one, or give it 'fn {shown}.compare(other {shown}) Int'"
			} else {
				f"{shown} has no order; compare values that have one, such as numbers or text"
			}
			cx.report(
				span.clone(),
				"MS3000",
				f"ordering requires Comparable operands; {why}",
			)
		}

		var ord_hk = HK_CMP_GE

		if op == BOP_LT {
			ord_hk = HK_CMP_LT
		} else if op == BOP_LE {
			ord_hk = HK_CMP_LE
		} else if op == BOP_GT {
			ord_hk = HK_CMP_GT
		}

		return cx.hir.add_node(ord_hk, TY_BOOL, lhs, rhs, span)
	}

	// Arithmetic ops: explicit checked operations in HIR. An operand already in error
	// leaves the other unjudged, as C gives the whole operation no type.
	operands_known := not cx.has_error_ty(lty) and not cx.has_error_ty(rty)
	if operands_known and not is_int_type(lty) and not is_float_type(lty) {
		cx.report(
			span.clone(),
			"MS3000",
			f"arithmetic requires Int, found {type_show(cx.hir, lty)}",
		)
	}
	if operands_known and not is_int_type(rty) and not is_float_type(rty) {
		cx.report(
			span.clone(),
			"MS3000",
			f"arithmetic requires Int, found {type_show(cx.hir, rty)}",
		)
	}
	cx.bump_purity(PURITY_PARTIAL)

	var arith_hk = HK_MOD_CHECKED

	if op == BOP_ADD {
		arith_hk = HK_ADD_CHECKED
	} else if op == BOP_SUB {
		arith_hk = HK_SUB_CHECKED
	} else if op == BOP_MUL {
		arith_hk = HK_MUL_CHECKED
	} else if op == BOP_DIV {
		arith_hk = HK_DIV_CHECKED
	}

	var out_ty = lty
	if cx.has_error_ty(
		lty
	) or cx.has_error_ty(rty) { out_ty = TY_ERROR }
	return cx.hir.add_node(arith_hk, out_ty, lhs, rhs, span)
}
