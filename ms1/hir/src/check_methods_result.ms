// Result built-in methods.
import (
	emit_to_string from "./check_methods_eq.ms",
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_IF,
	HK_INDIRECT_CALL,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_WRAP,
	HK_RES_ERR,
	HK_RES_IS_OK,
	HK_RES_OK,
	HK_RES_UNWRAP_ERR,
	HK_RES_UNWRAP_OK,
	HK_STR_CONCAT from "./hir.ms",
	TY_BOOL,
	TY_STRING,
	TY_VOID,
	fn_ty_idx,
	is_fn_ty,
	is_result_ty,
	make_nullable_ty from "./types.ms",
	Span from "@syntax/span.ms",
)

fn emit_result_get(var cx Checker, recv_val, rty UInt32, move span Span) UInt32 {
	ok_ty := cx.result_ok(rty)
	err_ty := cx.result_err(rty)
	core_file := cx.stdlib_file_id("@std/core.ms")
	core_span := Span(core_file, 0, 1)
	tag_n := cx.hir.tags.length()
	r_id := cx.declare_compiler(f"__rg_r_{tag_n}", rty, false)
	d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
	g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
	is_ok := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, core_span.clone())
	is_err := cx.hir.add_node(HK_NOT, TY_BOOL, is_ok, 0, core_span.clone())
	g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
	err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r1, 0, core_span.clone())
	err_s := emit_to_string(cx, err_v, err_ty, core_span.clone())
	m0 := cx.emit_str_lit("called Result.get() on error: ", core_span.clone())
	m1 := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m0, err_s, core_span.clone())
	m2 := cx.emit_str_lit(
		"; check is_ok first, or use get_or(default)",
		core_span.clone(),
	)
	msg := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, m1, m2, core_span.clone())
	panic_h := cx.panic_call(msg, core_span.clone())
	pex := cx.hir.push_extra(panic_h)
	_pe := cx.hir.push_extra(HIR_NONE)
	chk := cx.hir.add_node(HK_IF, TY_VOID, is_err, pex, core_span.clone())
	g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
	unw := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r2, 0, core_span.clone())
	inner := cx.emit_block_expr(ok_ty, [chk, unw], core_span)
	scoped := cx.wrap_inline_scope("Result.get", core_file, span.clone(), inner)
	return cx.emit_block_expr(ok_ty, [d_r, scoped], span)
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
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__rgo_r_{tag_n}", rty, false)
		fb_id := cx.declare_compiler(f"__rgo_f_{tag_n}", ok_ty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		d_fb := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fb_id, fb, span.clone())
		g_r := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_fb := cx.hir.add_node(HK_LOCAL_GET, ok_ty, fb_id, 0, span.clone())
		sel := cx.hir.add_node(HK_NULLABLE_OR, ok_ty, g_r, g_fb, span.clone())
		return cx.emit_block_expr(ok_ty, [d_r, d_fb, sel], span)
	}

	if mname == "get_or_else" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		err_ty := cx.result_err(rty)
		core_file := cx.stdlib_file_id("@std/core.ms")
		core_span := Span(core_file, 0, 1)
		fn_h := args[0]
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__rge_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, core_span.clone())
		ok_v := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, core_span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, core_span.clone())
		fty := cx.hir.ty(fn_h)
		argc_f := if is_fn_ty(fty) {
			cx.hir.fn_sig_params[fn_ty_idx(fty)].length()
		} else {
			0
		}
		cex := cx.hir.push_extra(argc_f.to_uint32() or 0)
		if argc_f >= 1 { _a := cx.hir.push_extra(err_v) }

		call_h := cx.hir.add_node(HK_INDIRECT_CALL, ok_ty, fn_h, cex, core_span.clone())
		iex := cx.hir.push_extra(ok_v)
		_e := cx.hir.push_extra(call_h)
		if_h := cx.hir.add_node(HK_IF, ok_ty, cond, iex, core_span)
		scoped := cx.wrap_inline_scope(
			"Result.get_or_else",
			core_file,
			span.clone(),
			if_h,
		)
		return cx.emit_block_expr(ok_ty, [d_r, scoped], span)
	}

	if mname == "map" and args.length() == 1 {
		ok_ty := cx.result_ok(rty)
		err_ty := cx.result_err(rty)
		core_file := cx.stdlib_file_id("@std/core.ms")
		core_span := Span(core_file, 0, 1)
		fn_h := args[0]
		fty := cx.hir.ty(fn_h)
		out_ok := if is_fn_ty(fty) { cx.hir.fn_sig_rets[fn_ty_idx(fty)] } else { ok_ty }
		out_rty := cx.intern_result_ty(out_ok, err_ty)
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_temp(f"__rmap_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, core_span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, core_span.clone())
		ok_v := cx.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g_r1, 0, core_span.clone())
		cex := cx.hir.push_extra(1)
		_a := cx.hir.push_extra(ok_v)
		mapped := cx.hir.add_node(
			HK_INDIRECT_CALL,
			out_ok,
			fn_h,
			cex,
			core_span.clone(),
		)
		ok_res := cx.hir.add_node(HK_RES_OK, out_rty, mapped, 0, core_span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, core_span.clone())
		err_res := cx.hir.add_node(HK_RES_ERR, out_rty, err_v, 0, core_span.clone())
		iex := cx.hir.push_extra(ok_res)
		_e := cx.hir.push_extra(err_res)
		if_h := cx.hir.add_node(HK_IF, out_rty, cond, iex, core_span)
		scoped := cx.wrap_inline_scope("Result.map", core_file, span.clone(), if_h)
		return cx.emit_block_expr(out_rty, [d_r, scoped], span)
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
		fty := cx.hir.ty(fn_h)
		tag_n := cx.hir.tags.length()
		r_id := cx.declare_compiler(f"__roe_{tag_n}", rty, false)
		d_r := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, recv_val, span.clone())
		f_id := cx.declare_temp(f"__roef_{tag_n}", fty, false)
		d_f := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, f_id, fn_h, span.clone())
		g_f := cx.hir.add_node(HK_LOCAL_GET, fty, f_id, 0, span.clone())
		g_r0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		g_r2 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
		cond := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_r0, 0, span.clone())
		err_v := cx.hir.add_node(HK_RES_UNWRAP_ERR, err_ty, g_r2, 0, span.clone())
		argc_f := if is_fn_ty(fty) {
			cx.hir.fn_sig_params[fn_ty_idx(fty)].length()
		} else {
			0
		}
		cex := cx.hir.push_extra(argc_f.to_uint32() or 0)
		if argc_f >= 1 { _a := cx.hir.push_extra(err_v) }

		alt_r := cx.hir.add_node(HK_INDIRECT_CALL, rty, g_f, cex, span.clone())
		iex := cx.hir.push_extra(g_r1)
		_e := cx.hir.push_extra(alt_r)
		if_h := cx.hir.add_node(HK_IF, rty, cond, iex, span.clone())
		return cx.emit_block_expr(rty, [d_r, d_f, if_h], span)
	}

	return HIR_NONE
}
// Whether `ty` is a runtime object the program holds as one word (BigInt), whose
// operators are calls of its own methods.
