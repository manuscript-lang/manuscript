// String and Bytes built-in methods.
import (
	emit_slice_result from "./check_methods_list_util.ms",
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_BLOCK,
	HK_BYTES_DECODE_UTF8,
	HK_BYTES_INDEX_OF_BYTE,
	HK_BYTES_VIEW,
	HK_CAST,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_EXPR_STMT,
	HK_IF,
	HK_INT_LIT,
	HK_INT_TO_STR,
	HK_LIST_APPEND,
	HK_LIST_CLEAR,
	HK_LIST_CLONE,
	HK_LIST_EXTEND,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_LEN,
	HK_LIST_NEW,
	HK_LIST_SET,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_NEG_CHECKED,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_WRAP,
	HK_OR,
	HK_PTR_STORE,
	HK_STR_CLONE,
	HK_STR_CONCAT,
	HK_STR_CONTAINS,
	HK_STR_ENDS_WITH,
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
	HK_SUB_CHECKED from "./hir.ms",
	TY_BOOL,
	TY_BYTES,
	TY_FLOAT64,
	TY_INT,
	TY_STRING,
	TY_UINT8,
	TY_VOID,
	make_nullable_ty from "./types.ms",
	Span from "@syntax/span.ms",
)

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

	if (mname == "min" or mname == "max") and argc == 1 {
		other := args[0]
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__smn_a_{tag_n}", TY_STRING, false)
		b_id := cx.declare_compiler(f"__smn_b_{tag_n}", TY_STRING, false)
		da := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		db := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, other, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, b_id, 0, span.clone())
		cmp := cx.extern_runtime_call(
			"msrt_string_compare",
			[TY_STRING, TY_STRING],
			TY_INT,
			[ga0, gb0],
			span.clone(),
		)
		zero := cx.emit_int_lit(TY_INT, 0, span.clone())
		cmp_op := if mname == "min" { HK_CMP_LE } else { HK_CMP_GE }
		cond := cx.hir.add_node(cmp_op, TY_BOOL, cmp, zero, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, b_id, 0, span.clone())
		ca := cx.hir.add_node(HK_STR_CLONE, TY_STRING, ga1, 0, span.clone())
		cb := cx.hir.add_node(HK_STR_CLONE, TY_STRING, gb1, 0, span.clone())
		ie := cx.hir.push_extra(ca)
		_e := cx.hir.push_extra(cb)
		res := cx.hir.add_node(HK_IF, TY_STRING, cond, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, res, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [da, db, fin], span)
	}

	if mname == "clamp" and argc == 2 {
		lo := args[0]
		hi := args[1]
		tag_n := cx.hir.tags.length()
		v_id := cx.declare_compiler(f"__scl_v_{tag_n}", TY_STRING, false)
		lo_id := cx.declare_compiler(f"__scl_l_{tag_n}", TY_STRING, false)
		hi_id := cx.declare_compiler(f"__scl_h_{tag_n}", TY_STRING, false)
		dv := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, recv_val, span.clone())
		dlo := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lo_id, lo, span.clone())
		dhi := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, hi_id, hi, span.clone())
		gl0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, lo_id, 0, span.clone())
		gh0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, hi_id, 0, span.clone())
		c_lh := cx.extern_runtime_call(
			"msrt_string_compare",
			[TY_STRING, TY_STRING],
			TY_INT,
			[gl0, gh0],
			span.clone(),
		)
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		bad := cx.hir.add_node(HK_CMP_GT, TY_BOOL, c_lh, z0, span.clone())
		msg_id := cx.hir.strings.intern("clamp: low must not be greater than high")
		msg_h := cx.hir.add_node(HK_STR_LIT, TY_STRING, msg_id, 0, span.clone())
		panic_h := cx.extern_runtime_call(
			"msrt_panic",
			[TY_STRING],
			TY_VOID,
			[msg_h],
			span.clone(),
		)
		panic_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, panic_h, 0, span.clone())
		pe := cx.hir.push_extra(panic_st)
		pblk := cx.hir.add_node(HK_BLOCK, TY_VOID, pe, 1, span.clone())
		chk_ex := cx.hir.push_extra(pblk)
		_ce := cx.hir.push_extra(HIR_NONE)
		chk := cx.hir.add_node(HK_IF, TY_VOID, bad, chk_ex, span.clone())
		gv0 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, v_id, 0, span.clone())
		gl1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, lo_id, 0, span.clone())
		c_vl := cx.extern_runtime_call(
			"msrt_string_compare",
			[TY_STRING, TY_STRING],
			TY_INT,
			[gv0, gl1],
			span.clone(),
		)
		z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
		lt_lo := cx.hir.add_node(HK_CMP_LT, TY_BOOL, c_vl, z1, span.clone())
		gv1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, v_id, 0, span.clone())
		gh1 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, hi_id, 0, span.clone())
		c_vh := cx.extern_runtime_call(
			"msrt_string_compare",
			[TY_STRING, TY_STRING],
			TY_INT,
			[gv1, gh1],
			span.clone(),
		)
		z2 := cx.emit_int_lit(TY_INT, 0, span.clone())
		gt_hi := cx.hir.add_node(HK_CMP_GT, TY_BOOL, c_vh, z2, span.clone())
		gh2 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, hi_id, 0, span.clone())
		gv2 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, v_id, 0, span.clone())
		ch := cx.hir.add_node(HK_STR_CLONE, TY_STRING, gh2, 0, span.clone())
		cv := cx.hir.add_node(HK_STR_CLONE, TY_STRING, gv2, 0, span.clone())
		ie2 := cx.hir.push_extra(ch)
		_e2 := cx.hir.push_extra(cv)
		hi_if := cx.hir.add_node(HK_IF, TY_STRING, gt_hi, ie2, span.clone())
		gl2 := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, lo_id, 0, span.clone())
		cl := cx.hir.add_node(HK_STR_CLONE, TY_STRING, gl2, 0, span.clone())
		ie1 := cx.hir.push_extra(cl)
		_e1 := cx.hir.push_extra(hi_if)
		res := cx.hir.add_node(HK_IF, TY_STRING, lt_lo, ie1, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_STRING, res, 0, span.clone())
		return cx.emit_block_expr(TY_STRING, [dv, dlo, dhi, chk, fin], span)
	}

	if mname == "count" and argc == 1 {
		part := args[0]
		return cx.extern_runtime_call(
			"msrt_string_count",
			[TY_STRING, TY_STRING],
			TY_INT,
			[recv_val, part],
			span,
		)
	}

	if mname == "normalize" and argc >= 1 and argc <= 2 {
		form_arg := args[0]
		opt_int_ty := make_nullable_ty(TY_INT)
		max_arg := if argc == 2 {
			coerce_expr(cx, args[1], opt_int_ty, span.clone())
		} else {
			cx.hir.add_node(HK_NULL, opt_int_ty, 0, 0, span.clone())
		}
		return cx.extern_runtime_call(
			"msrt_string_normalize",
			[TY_STRING, TY_STRING, opt_int_ty],
			cx.make_result_ty(TY_STRING),
			[recv_val, form_arg, max_arg],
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
