// List helpers for join, chunks, truncate, slice, and sort.
import (
	emit_to_string from "./check_methods_eq.ms",
	list_place, list_read from "./check_methods_list_place.ms",
	Checker from "./check_state.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_EXPR_STMT,
	HK_IF,
	HK_INDIRECT_CALL,
	HK_INT_TO_STR,
	HK_LIST_APPEND,
	HK_LIST_GET,
	HK_LIST_JOIN,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_NEW,
	HK_LIST_POP,
	HK_LIST_SET,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_OR,
	HK_RES_ERR,
	HK_RES_OK,
	HK_STR_CONCAT,
	HK_SUB_CHECKED,
	HK_VALUE_CLONE,
	HK_WHILE from "./hir.ms",
	TY_BOOL,
	TY_BYTES,
	TY_INT,
	TY_STRING,
	TY_UINT8,
	TY_VOID,
	fn_ty_idx,
	make_nullable_ty from "./types.ms",
	Span from "@syntax/span.ms",
)

// `slice(start, end)` on a list or Bytes: a copy of [start, end), or an Error when
// the bounds fall outside 0 <= start <= end <= length().
export fn emit_list_join(
	var cx Checker,
	recv_val,
	rty,
	sep_h UInt32,
	move span Span,
) UInt32 {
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

export fn emit_list_chunks_windows(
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

export fn emit_list_truncate(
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

export fn emit_drain_bounds_check(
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

fn emit_norm_slice_bound(var cx Checker, idx_id, len_id UInt32, move span Span) UInt32 {
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	is_neg := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, z0, span.clone())
	g_l := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	sum := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_l, g_i1, span.clone())
	set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, sum, span.clone())
	iex := cx.hir.push_extra(set_i)
	_ie := cx.hir.push_extra(HIR_NONE)
	return cx.hir.add_node(HK_IF, TY_VOID, is_neg, iex, span)
}

export fn emit_slice_result(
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
	st_id := cx.declare_compiler(f"__lsl_a_{tag_n}", TY_INT, true)
	en_id := cx.declare_compiler(f"__lsl_b_{tag_n}", TY_INT, true)
	len_id := cx.declare_compiler(f"__lsl_l_{tag_n}", TY_INT, false)
	raw_st_id := cx.declare_compiler(f"__lsl_ra_{tag_n}", TY_INT, false)
	raw_en_id := cx.declare_compiler(f"__lsl_rb_{tag_n}", TY_INT, false)
	d_raw_st := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, raw_st_id, start_h, span.clone())
	d_raw_en := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, raw_en_id, end_h, span.clone())
	g_ra := cx.hir.add_node(HK_LOCAL_GET, TY_INT, raw_st_id, 0, span.clone())
	g_rb := cx.hir.add_node(HK_LOCAL_GET, TY_INT, raw_en_id, 0, span.clone())
	d_src := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
	d_st := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, st_id, g_ra, span.clone())
	d_en := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, en_id, g_rb, span.clone())
	g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
	d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
	norm_st := emit_norm_slice_bound(cx, st_id, len_id, span.clone())
	norm_en := emit_norm_slice_bound(cx, en_id, len_id, span.clone())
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
	var err_msg_h = HIR_NONE

	if rty == TY_BYTES {
		err_msg_h = cx.emit_str_lit("binary: value out of range", span.clone())
	} else {
		p0 := cx.emit_str_lit("collection: value out of range: slice(", span.clone())
		g_ra_err := cx.hir.add_node(HK_LOCAL_GET, TY_INT, raw_st_id, 0, span.clone())
		s_a := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_ra_err, 0, span.clone())
		p1 := cx.emit_str_lit(", ", span.clone())
		g_rb_err := cx.hir.add_node(HK_LOCAL_GET, TY_INT, raw_en_id, 0, span.clone())
		s_b := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_rb_err, 0, span.clone())
		p2 := cx.emit_str_lit(") of a list with ", span.clone())
		g_l_err := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		s_l := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, g_l_err, 0, span.clone())
		p3 := cx.emit_str_lit(" items", span.clone())
		c_a := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, p0, s_a, span.clone())
		c_b := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, c_a, p1, span.clone())
		c_c := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, c_b, s_b, span.clone())
		c_d := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, c_c, p2, span.clone())
		c_e := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, c_d, s_l, span.clone())
		err_msg_h = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, c_e, p3, span.clone())
	}

	err_s := cx.emit_error_with_kind(err_msg_h, "ERANGE", span.clone())
	err_h := cx.hir.add_node(HK_RES_ERR, res_ty, err_s, 0, span.clone())
	ie := cx.hir.push_extra(ok_h)
	_eb := cx.hir.push_extra(err_h)
	if_h := cx.hir.add_node(HK_IF, res_ty, ok_c, ie, span.clone())
	return cx.emit_block_expr(
		res_ty,
		[d_src, d_raw_st, d_raw_en, d_st, d_en, d_len, norm_st, norm_en, if_h],
		span,
	)
}

export fn emit_list_slice_copy(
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
	var stmts = List[UInt32]()
	var src_id UInt32 = 0

	if cx.hir.tag(recv_val) == HK_LOCAL_GET {
		src_id = cx.hir.lhs(recv_val)
	} else {
		src_id = cx.declare_compiler(f"__sl_s_{tag_n}", rty, false)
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

	out_id := cx.declare_compiler(f"__sl_o_{tag_n}", rty, true)
	idx_id := cx.declare_compiler(f"__sl_i_{tag_n}", TY_INT, true)
	end_id := cx.declare_compiler(f"__sl_e_{tag_n}", TY_INT, false)
	lex := cx.hir.push_extra(0)
	empty_l := cx.hir.add_node(HK_LIST_LIT, rty, lex, 0, span.clone())
	stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone()))
	stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, start_h, span.clone()))
	stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, end_h, span.clone()))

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
	stmts.append(cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone()))

	g_out := cx.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	stmts.append(cx.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone()))
	return cx.emit_block_expr(rty, stmts, span)
}

export fn emit_clamp_index(var cx Checker, n_h, len_h UInt32, move span Span) UInt32 {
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

export fn emit_list_sort_body(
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
	cx.hir.raw_list_gets.add(oj2)

	optr0 := list_place(cx, out_id, ptr_h, rty, span.clone())
	sex0 := cx.hir.push_extra(jp1)
	_sv0 := cx.hir.push_extra(oj2)
	set_shift := cx.hir.add_node(HK_LIST_SET, TY_VOID, optr0, sex0, span.clone())
	cx.hir.raw_list_sets.add(set_shift)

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
	cx.hir.raw_list_sets.add(set_key)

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
