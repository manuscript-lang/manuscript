// List search and the List method dispatcher.
import (
	emit_equal, emit_to_string from "./check_methods_eq.ms",
	emit_list_higher_order from "./check_methods_list_ops.ms",
	emit_clamp_index,
	emit_list_chunks_windows,
	emit_list_join,
	emit_list_slice_copy,
	emit_list_sort_body,
	emit_slice_result from "./check_methods_list_util.ms",
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BOOL_LIT,
	HK_CALL,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_EXPR_STMT,
	HK_FN_VALUE,
	HK_IF,
	HK_LIST_APPEND,
	HK_LIST_CLONE,
	HK_LIST_EXTEND,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_NEW,
	HK_LIST_REPEAT,
	HK_LIST_SORT,
	HK_LIST_SORT_CMP,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_WRAP,
	HK_OR,
	HK_SUB_CHECKED,
	HK_VALUE_CLONE,
	HK_WHILE from "./hir.ms",
	TY_BOOL,
	TY_INT,
	TY_STRING,
	TY_VOID,
	is_float_type,
	make_nullable_ty from "./types.ms",
	Span from "@syntax/span.ms",
)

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
	eq := emit_equal(cx, el, g_n, ety, span.clone())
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
		var stmts = List[UInt32]()
		var src_id UInt32 = 0

		if cx.hir.tag(recv_val) == HK_LOCAL_GET {
			src_id = cx.hir.lhs(recv_val)
		} else {
			src_id = cx.declare_compiler(f"__tk_s_{tag_n}", rty, false)
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					src_id,
					recv_val,
					span.clone(),
				)
			)
		}

		cnt_id := cx.declare_compiler(f"__tk_c_{tag_n}", TY_INT, false)
		stmts.append(
			cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				cnt_id,
				cnt_h,
				span.clone(),
			)
		)

		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		g_c := cx.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
		end_h := emit_clamp_index(cx, g_c, ln, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		res := emit_list_slice_copy(cx, g_s1, rty, z0, end_h, span.clone())
		stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone()))
		return cx.emit_block_expr(rty, stmts, span)
	}

	if mname == "drop" and argc == 1 {
		cnt_h := args[0]
		tag_n := cx.hir.tags.length()
		var stmts = List[UInt32]()
		var src_id UInt32 = 0

		if cx.hir.tag(recv_val) == HK_LOCAL_GET {
			src_id = cx.hir.lhs(recv_val)
		} else {
			src_id = cx.declare_compiler(f"__dr_s_{tag_n}", rty, false)
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					src_id,
					recv_val,
					span.clone(),
				)
			)
		}

		cnt_id := cx.declare_compiler(f"__dr_c_{tag_n}", TY_INT, false)
		len_id := cx.declare_compiler(f"__dr_n_{tag_n}", TY_INT, false)
		stmts.append(
			cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				cnt_id,
				cnt_h,
				span.clone(),
			)
		)

		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone()))

		g_c := cx.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
		g_n0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		start_h := emit_clamp_index(cx, g_c, g_n0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_n1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		res := emit_list_slice_copy(cx, g_s1, rty, start_h, g_n1, span.clone())
		stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone()))
		return cx.emit_block_expr(rty, stmts, span)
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
			ety := cx.list_elem(rty)
			cmp_fid := cx.lookup_method_fn(ety, "compare")
			var srt = HIR_NONE

			if cmp_fid != null {
				cx.pending_funcs.append(cmp_fid)

				fn_ty := cx.intern_fn_ty([ety, ety], TY_INT)
				cmp_v := cx.hir.add_node(HK_FN_VALUE, fn_ty, cmp_fid, 0, span.clone())
				srt = cx.hir.add_node(
					HK_LIST_SORT_CMP,
					TY_VOID,
					optr,
					cmp_v,
					span.clone(),
				)
			} else {
				srt = cx.hir.add_node(HK_LIST_SORT, TY_VOID, optr, 0, span.clone())
			}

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
		fb := coerce_expr(cx, args[1], ety, span.clone())
		tag_n := cx.hir.tags.length()
		i_id := cx.declare_compiler(f"__go_i_{tag_n}", TY_INT, false)
		d_id := cx.declare_compiler(f"__go_d_{tag_n}", ety, false)
		i_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, args[0], span.clone())
		d_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, d_id, fb, span.clone())
		g_idx := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
		opt_h := cx.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			g_idx,
			span.clone(),
		)
		g_def := cx.hir.add_node(HK_LOCAL_GET, ety, d_id, 0, span.clone())
		or_h := cx.hir.add_node(HK_NULLABLE_OR, ety, opt_h, g_def, span.clone())
		return cx.emit_block_expr(ety, [i_def, d_def, or_h], span)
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
			cmp_fid := cx.lookup_method_fn(ety, "compare")

			if cmp_fid != null {
				cx.pending_funcs.append(cmp_fid)

				cex := cx.hir.push_extra(2)
				_a0 := cx.hir.push_extra(g_e0)
				_a1 := cx.hir.push_extra(g_b0)
				cv := cx.hir.add_node(HK_CALL, TY_INT, cmp_fid, cex, span.clone())
				z2 := cx.emit_int_lit(TY_INT, 0, span.clone())
				cmp_h = cx.hir.add_node(
					if mname == "min" { HK_CMP_LT } else { HK_CMP_GT },
					TY_BOOL,
					cv,
					z2,
					span.clone(),
				)
			} else if is_float_type(ety) {
				raw_cmp := cx.hir.add_node(
					if mname == "min" { HK_CMP_LT } else { HK_CMP_GT },
					TY_BOOL,
					g_e0,
					g_b0,
					span.clone(),
				)
				g_e_a := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
				g_e_b := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
				g_b_a := cx.hir.add_node(HK_LOCAL_GET, ety, best_id, 0, span.clone())
				g_b_b := cx.hir.add_node(HK_LOCAL_GET, ety, best_id, 0, span.clone())
				var nan_fix = HIR_NONE

				if mname == "min" {
					b_nan := cx.hir.add_node(
						HK_CMP_NE,
						TY_BOOL,
						g_b_a,
						g_b_b,
						span.clone(),
					)
					e_ok := cx.hir.add_node(
						HK_CMP_EQ,
						TY_BOOL,
						g_e_a,
						g_e_b,
						span.clone(),
					)
					nan_fix = cx.hir.add_node(
						HK_AND,
						TY_BOOL,
						b_nan,
						e_ok,
						span.clone(),
					)
				} else {
					e_nan := cx.hir.add_node(
						HK_CMP_NE,
						TY_BOOL,
						g_e_a,
						g_e_b,
						span.clone(),
					)
					b_ok := cx.hir.add_node(
						HK_CMP_EQ,
						TY_BOOL,
						g_b_a,
						g_b_b,
						span.clone(),
					)
					nan_fix = cx.hir.add_node(
						HK_AND,
						TY_BOOL,
						e_nan,
						b_ok,
						span.clone(),
					)
				}

				cmp_h = cx.hir.add_node(HK_OR, TY_BOOL, raw_cmp, nan_fix, span.clone())
			} else {
				cmp_h = cx.hir.add_node(
					if mname == "min" { HK_CMP_LT } else { HK_CMP_GT },
					TY_BOOL,
					g_e0,
					g_b0,
					span.clone(),
				)
			}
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
