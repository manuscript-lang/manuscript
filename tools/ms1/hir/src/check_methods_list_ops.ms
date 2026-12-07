// List higher-order and mutating built-in methods.
import (
	list_place, list_read from "./check_methods_list_place.ms",
	emit_drain_bounds_check,
	emit_list_slice_copy,
	emit_list_truncate from "./check_methods_list_util.ms",
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BOOL_LIT,
	HK_CMP_GT,
	HK_CMP_LT,
	HK_EXPR_STMT,
	HK_FN_VALUE,
	HK_IF,
	HK_INDIRECT_CALL,
	HK_LIST_APPEND,
	HK_LIST_CLEAR,
	HK_LIST_ELEM_ADDR,
	HK_LIST_EXTEND,
	HK_LIST_GET,
	HK_LIST_INSERT,
	HK_LIST_LEN,
	HK_LIST_NEW,
	HK_LIST_POP,
	HK_LIST_REMOVE,
	HK_LIST_SET,
	HK_LIST_SORT,
	HK_LIST_SORT_CMP,
	HK_LIST_SPLICE,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_WRAP,
	HK_SUB_CHECKED,
	HK_WHILE from "./hir.ms",
	TY_BOOL,
	TY_INT,
	TY_VOID,
	fn_ty_idx,
	is_fn_ty,
	is_list_ty,
	make_nullable_ty from "./types.ms",
	Span from "@syntax/span.ms",
)

export fn emit_list_higher_order(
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
			cb_is_var := (
				is_fn_ty(fty)
				and fn_ty_idx(fty) < cx.hir.fn_sig_param_vars.length()
				and not cx.hir.fn_sig_param_vars[
					fn_ty_idx(fty)
				].is_empty()
				and cx.hir.fn_sig_param_vars[fn_ty_idx(fty)][0]
			)
			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			var el = HIR_NONE

			if cb_is_var {
				g_sa := cx.hir.add_node(HK_LOCAL_ADDR, rty, src_id, 0, span.clone())
				el = cx.hir.add_node(HK_LIST_ELEM_ADDR, ety, g_sa, g_i1, span.clone())
			} else {
				g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
				el = cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
			}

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
			fidx_id := cx.declare_compiler(f"__lho_fi_{tag_n}", TY_INT, true)
			fnd_id := cx.declare_compiler(f"__lho_d_{tag_n}", TY_BOOL, true)
			neg1 := cx.emit_int_lit(TY_INT, -1, span.clone())
			d_fidx := cx.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				fidx_id,
				neg1,
				span.clone(),
			)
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
			g_if := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			set_fi := cx.hir.add_node(
				HK_LOCAL_SET,
				TY_VOID,
				fidx_id,
				g_if,
				span.clone(),
			)
			bt := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
			set_d := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, fnd_id, bt, span.clone())
			tb := cx.emit_block_expr(TY_VOID, [set_fi, set_d], span.clone())
			ie := cx.hir.push_extra(tb)
			_el := cx.hir.push_extra(HIR_NONE)
			if_h := cx.hir.add_node(HK_IF, TY_VOID, pred, ie, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [d_el, if_h, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			g_d1 := cx.hir.add_node(HK_LOCAL_GET, TY_BOOL, fnd_id, 0, span.clone())
			g_fi := cx.hir.add_node(HK_LOCAL_GET, TY_INT, fidx_id, 0, span.clone())
			g_s2 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
			hit_v := if mname == "find" {
				cx.hir.add_node(HK_LIST_GET, ety, g_s2, g_fi, span.clone())
			} else {
				g_fi
			}
			hit_wrap := cx.hir.add_node(
				HK_NULLABLE_WRAP,
				opt_ty,
				hit_v,
				0,
				span.clone(),
			)
			hit_blk := cx.emit_block_expr(opt_ty, [hit_wrap], span.clone())
			nil_h := cx.hir.add_node(HK_NULL, opt_ty, 0, 0, span.clone())
			miss_blk := cx.emit_block_expr(opt_ty, [nil_h], span.clone())
			rex := cx.hir.push_extra(hit_blk)
			_re := cx.hir.push_extra(miss_blk)
			fin_if := cx.hir.add_node(HK_IF, opt_ty, g_d1, rex, span.clone())
			fin := cx.hir.add_node(HK_EXPR_STMT, opt_ty, fin_if, 0, span.clone())
			return cx.emit_block_expr(
				opt_ty,
				[d_src, d_fn, d_idx, d_len, d_fidx, d_fnd, wloop, fin],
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
		other_h := coerce_expr(cx, args[0], rty, span.clone())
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
			ety := cx.list_elem(rty)
			cmp_fid := cx.lookup_method_fn(ety, "compare")

			if cmp_fid != null {
				cx.pending_funcs.append(cmp_fid)

				fn_ty := cx.intern_fn_ty([ety, ety], TY_INT)
				cmp_v := cx.hir.add_node(HK_FN_VALUE, fn_ty, cmp_fid, 0, span.clone())
				return cx.hir.add_node(HK_LIST_SORT_CMP, TY_VOID, ptr_h, cmp_v, span)
			}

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
		val_id := cx.declare_compiler(f"__lrp_v_{tag_n}", ety, false)
		old_id := cx.declare_compiler(f"__lrp_o_{tag_n}", ety, false)
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, args[0], span.clone())
		val_h := coerce_expr(cx, args[1], ety, span.clone())
		d_val := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, val_id, val_h, span.clone())
		g_l0 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		old_v := cx.hir.add_node(HK_LIST_GET, ety, g_l0, g_i0, span.clone())
		cx.hir.raw_list_gets.add(old_v)

		d_old := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, old_id, old_v, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_v1 := cx.hir.add_node(HK_LOCAL_GET, ety, val_id, 0, span.clone())
		hex := cx.hir.push_extra(g_i1)
		_v := cx.hir.push_extra(g_v1)
		set_h := cx.hir.add_node(HK_LIST_SET, TY_VOID, ptr_h, hex, span.clone())
		cx.hir.raw_list_sets.add(set_h)

		g_old := cx.hir.add_node(HK_LOCAL_GET, ety, old_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, ety, g_old, 0, span.clone())
		return cx.emit_block_expr(ety, [d_idx, d_val, d_old, set_h, fin], span)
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
		cx.hir.raw_list_gets.add(av)

		d_a := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, av, span.clone())
		g_l1 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_j0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
		bv := cx.hir.add_node(HK_LIST_GET, ety, g_l1, g_j0, span.clone())
		cx.hir.raw_list_gets.add(bv)

		d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, bv, span.clone())
		p1 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
		g_b := cx.hir.add_node(HK_LOCAL_GET, ety, b_id, 0, span.clone())
		h1 := cx.hir.push_extra(g_i1)
		_v1 := cx.hir.push_extra(g_b)
		s1 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p1, h1, span.clone())
		cx.hir.raw_list_sets.add(s1)

		p2 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_j1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
		g_a := cx.hir.add_node(HK_LOCAL_GET, ety, a_id, 0, span.clone())
		h2 := cx.hir.push_extra(g_j1)
		_v2 := cx.hir.push_extra(g_a)
		s2 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p2, h2, span.clone())
		cx.hir.raw_list_sets.add(s2)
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
		cx.hir.raw_list_gets.add(tv)

		d_tmp := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, tmp_id, tv, span.clone())
		g_l2 := list_read(cx, recv_local, recv_val, rty, span.clone())
		g_hi1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, hi_id, 0, span.clone())
		hv := cx.hir.add_node(HK_LIST_GET, ety, g_l2, g_hi1, span.clone())
		cx.hir.raw_list_gets.add(hv)

		p1 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_lo2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, lo_id, 0, span.clone())
		h1 := cx.hir.push_extra(g_lo2)
		_v1 := cx.hir.push_extra(hv)
		s1 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p1, h1, span.clone())
		cx.hir.raw_list_sets.add(s1)

		p2 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_hi2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, hi_id, 0, span.clone())
		g_t := cx.hir.add_node(HK_LOCAL_GET, ety, tmp_id, 0, span.clone())
		h2 := cx.hir.push_extra(g_hi2)
		_v2 := cx.hir.push_extra(g_t)
		s2 := cx.hir.add_node(HK_LIST_SET, TY_VOID, p2, h2, span.clone())
		cx.hir.raw_list_sets.add(s2)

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
		cx.hir.raw_list_gets.add(prev_el)

		p1 := list_place(cx, recv_local, ptr_h, rty, span.clone())
		g_k2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, k_id, 0, span.clone())
		h1 := cx.hir.push_extra(g_k2)
		_v1 := cx.hir.push_extra(prev_el)
		set_k := cx.hir.add_node(HK_LIST_SET, TY_VOID, p1, h1, span.clone())
		cx.hir.raw_list_sets.add(set_k)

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
		cx.hir.raw_list_sets.add(set_p)
		return cx.emit_block_expr(
			TY_VOID,
			[d_pos, d_val, d_k, app_h, wloop, set_p],
			span,
		)
	}

	if mname == "truncate" and argc == 1 and has_place {
		return emit_list_truncate(cx, recv_local, recv_val, ptr_h, rty, args[0], span)
	}

	if mname == "splice" and argc == 3 and has_place {
		p := list_place(cx, recv_local, ptr_h, rty, span.clone())
		sh := coerce_expr(cx, args[0], TY_INT, span.clone())
		ch := coerce_expr(cx, args[1], TY_INT, span.clone())
		rh := coerce_expr(cx, args[2], rty, span.clone())
		hex := cx.hir.push_extra(sh)
		_c := cx.hir.push_extra(ch)
		_r := cx.hir.push_extra(rh)
		return cx.hir.add_node(HK_LIST_SPLICE, TY_VOID, p, hex, span)
	}

	if mname == "drain" and argc == 2 and has_place {
		tag_n := cx.hir.tags.length()
		var eff_recv_val = recv_val
		var eff_ptr_h = ptr_h
		var stmts = List[UInt32]()

		if (
			recv_local == HIR_NONE
			and ptr_h != HIR_NONE
			and cx.hir.tag(ptr_h) == HK_LIST_ELEM_ADDR
		) {
			ridx_id := cx.declare_compiler(f"__lsp_ri_{tag_n}", TY_INT, false)
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF,
					TY_VOID,
					ridx_id,
					cx.hir.rhs(ptr_h),
					span.clone(),
				)
			)

			g_ri_p := cx.hir.add_node(HK_LOCAL_GET, TY_INT, ridx_id, 0, span.clone())
			eff_ptr_h = cx.hir.add_node(
				HK_LIST_ELEM_ADDR,
				rty,
				cx.hir.lhs(ptr_h),
				g_ri_p,
				span.clone(),
			)

			if recv_val != HIR_NONE and cx.hir.tag(recv_val) == HK_LIST_GET {
				g_ri_v := cx.hir.add_node(
					HK_LOCAL_GET,
					TY_INT,
					ridx_id,
					0,
					span.clone(),
				)
				eff_recv_val = cx.hir.add_node(
					HK_LIST_GET,
					rty,
					cx.hir.lhs(recv_val),
					g_ri_v,
					span.clone(),
				)
			}
		}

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
		g_l0 := list_read(cx, recv_local, eff_recv_val, rty, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_l0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		stmts.append(d_st)
		stmts.append(d_en)
		stmts.append(d_len)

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

			g_lr := list_read(cx, recv_local, eff_recv_val, rty, span.clone())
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

		g_l1 := list_read(cx, recv_local, eff_recv_val, rty, span.clone())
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

		g_l2 := list_read(cx, recv_local, eff_recv_val, rty, span.clone())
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

		p_clr := list_place(cx, recv_local, eff_ptr_h, rty, span.clone())
		stmts.append(cx.hir.add_node(HK_LIST_CLEAR, TY_VOID, p_clr, 0, span.clone()))

		p_ext := list_place(cx, recv_local, eff_ptr_h, rty, span.clone())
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
