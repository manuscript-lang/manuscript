// Map and Set built-in methods.
import (
	hashable, not_hashable from "./check_bounds.ms",
	emit_list_method from "./check_methods_list.ms",
	Checker from "./check_state.ms",
	coerce_expr, intern_set_ty, set_elem, targs_key from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BOOL_LIT,
	HK_CMP_EQ,
	HK_CMP_LT,
	HK_EXPR_STMT,
	HK_IF,
	HK_INDIRECT_CALL,
	HK_INT_LIT,
	HK_LIST_GET,
	HK_LIST_LEN,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_CLEAR,
	HK_MAP_CLONE,
	HK_MAP_CONTAINS,
	HK_MAP_ELEM_ADDR,
	HK_MAP_ENTRIES,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_LEN,
	HK_MAP_NEW,
	HK_MAP_REMOVE,
	HK_MAP_SET,
	HK_MAP_UPDATE,
	HK_MAP_VALUES,
	HK_NOT,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_VALUE_CLONE,
	HK_WHILE,
	HirStruct from "./hir.ms",
	TY_BOOL,
	TY_INT,
	TY_STRUCT_BASE,
	TY_VOID,
	fn_ty_idx,
	is_fn_ty,
	is_nullable_ty,
	make_nullable_ty,
	map_idx from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

export fn map_entry_struct_id(var cx Checker, rty UInt32) UInt32 {
	kt := cx.map_key(rty)
	vt := cx.map_val(rty)
	me_sid := cx.struct_id("MapEntry")

	if me_sid != null {
		bi := me_sid.to_int()
		targs := [kt, vt]
		tkey := targs_key(targs)
		cache_key := f"{bi}__{tkey}"
		cached := cx.mono_structs.get(cache_key)
		if cached != null { return cached }

		esid := cx.hir.structs.length().to_uint32() or 0
		mono_name := f"{cx.hir.structs[bi].name}__M{tkey}"
		cx.mono_structs[cache_key] = esid
		cx.hir.structs.append(
			HirStruct(
				esid,
				mono_name,
				["key", "value"],
				targs.clone(),
				generic_base: me_sid,
				type_args: targs,
			)
		)
		cx.struct_decl_nodes.append(AST_NONE)

		mi := if bi < cx.struct_mod_ids.length() { cx.struct_mod_ids[bi] } else { -1 }
		cx.struct_mod_ids.append(mi)
		cx.struct_method_decls.append([])
		return esid
	}

	ename := f"MapEntry_{map_idx(rty)}"
	for si in 0..cx.hir.structs.length() {
		if cx.hir.structs[si].name == ename {
			return si.to_uint32() or 0
		}
	}

	esid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(HirStruct(esid, ename, ["key", "value"], [kt, vt]))
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(-1)
	cx.struct_method_decls.append([])
	return esid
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
		esid := map_entry_struct_id(cx, rty)
		lt := cx.intern_list_ty(TY_STRUCT_BASE + esid)
		n := cx.hir.add_node(HK_MAP_ENTRIES, lt, recv_val, esid, span)
		cx.hir.cloned_nodes.append(n)
		return n
	}

	argc := args.length()

	if mname == "get" and argc == 1 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		return cx.hir.add_node(HK_MAP_GET, make_nullable_ty(vt), recv_val, kh, span)
	}

	if mname == "get_or" and argc == 2 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		raw_fh := coerce_expr(cx, args[1], vt, span.clone())
		fh := if not cx.needs_close(vt) {
			cx.hir.add_node(HK_VALUE_CLONE, vt, raw_fh, 0, span.clone())
		} else {
			raw_fh
		}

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

		if cx.needs_close(vt) {
			tag_n := cx.hir.tags.length()
			d_id := cx.declare_compiler(f"__go_d_{tag_n}", vt, false)
			d_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, d_id, fh, span.clone())
			g_def := cx.hir.add_node(HK_LOCAL_GET, vt, d_id, 0, span.clone())
			or_h := cx.hir.add_node(HK_NULLABLE_OR, vt, gh, g_def, span.clone())
			return cx.emit_block_expr(vt, [d_def, or_h], span)
		}

		return cx.hir.add_node(HK_NULLABLE_OR, vt, gh, fh, span)
	}

	if mname == "contains" and argc == 1 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		return cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, recv_val, kh, span)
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
			val_is_var := (
				is_fn_ty(fty)
				and fn_ty_idx(fty) < cx.hir.fn_sig_param_vars.length()
				and cx.hir.fn_sig_param_vars[
					fn_ty_idx(fty)
				].length() >= 2
				and cx.hir.fn_sig_param_vars[fn_ty_idx(fty)][1]
			)
			var pre_stmts = [d_m, d_ks, d_fn, d_idx, d_len]
			var mp_id = HIR_NONE

			if val_is_var and ptr_h != HIR_NONE {
				mp_id = cx.declare_compiler(f"__mho_mp_{tag_n}", rty, true)
				cx.mark_local_ptr(mp_id)
				pre_stmts.append(
					cx.hir.add_node(
						HK_LOCAL_DEF,
						TY_VOID,
						mp_id,
						ptr_h,
						span.clone(),
					)
				)
			}

			g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
			cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
			g_ks1 := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			kv := cx.hir.add_node(HK_LIST_GET, kt, g_ks1, g_i1, span.clone())
			k_id := cx.declare_compiler(f"__mho_kv_{tag_n}", kt, false)
			d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kv, span.clone())
			g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			var val_arg = HIR_NONE

			if mp_id != HIR_NONE {
				g_mp := cx.hir.add_node(HK_LOCAL_ADDR, rty, mp_id, 0, span.clone())
				val_arg = cx.hir.add_node(
					HK_MAP_ELEM_ADDR,
					vt,
					g_mp,
					g_k0,
					span.clone(),
				)
			} else {
				g_m1 := cx.hir.add_node(HK_LOCAL_GET, rty, m_id, 0, span.clone())
				v_opt := cx.hir.add_node(
					HK_MAP_GET,
					make_nullable_ty(vt),
					g_m1,
					g_k0,
					span.clone(),
				)
				val_arg = if is_nullable_ty(vt) {
					v_opt
				} else {
					cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, v_opt, 0, span.clone())
				}
			}

			g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
			g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			cex := cx.hir.push_extra(2)
			_a0 := cx.hir.push_extra(g_k1)
			_a1 := cx.hir.push_extra(val_arg)
			call_h := cx.hir.add_node(HK_INDIRECT_CALL, TY_VOID, g_f, cex, span.clone())
			call_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone())
			g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			one := cx.emit_int_lit(TY_INT, 1, span.clone())
			inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
			set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
			wbody := cx.emit_block_expr(TY_VOID, [d_k, call_st, set_i], span.clone())
			wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
			pre_stmts.append(wloop)
			return cx.emit_block_expr(TY_VOID, pre_stmts, span)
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
		vv := if is_nullable_ty(vt) {
			v_opt
		} else {
			cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, v_opt, 0, span.clone())
		}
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

	if ptr_h == HIR_NONE { return HIR_NONE }

	if (mname == "add" or mname == "set") and argc == 2 {
		if cx.needs_close(vt) { _vl := cx.intern_list_ty(vt) }

		kh := coerce_expr(cx, args[0], kt, span.clone())
		vh := coerce_expr(cx, args[1], vt, span.clone())
		hex := cx.hir.push_extra(kh)
		_v := cx.hir.push_extra(vh)
		return cx.hir.add_node(HK_MAP_SET, TY_VOID, ptr_h, hex, span)
	}

	if mname == "add_default" and argc == 2 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		vh := coerce_expr(cx, args[1], vt, span.clone())
		tag_n := cx.hir.tags.length()
		k_id := cx.declare_compiler(f"__mad_k_{tag_n}", kt, false)
		v_id := cx.declare_compiler(f"__mad_v_{tag_n}", vt, false)
		d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kh, span.clone())
		d_v := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, vh, span.clone())
		g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		has := cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, recv_val, g_k0, span.clone())
		missing := cx.hir.add_node(HK_NOT, TY_BOOL, has, 0, span.clone())
		g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		g_v1 := cx.hir.add_node(HK_LOCAL_GET, vt, v_id, 0, span.clone())
		hex := cx.hir.push_extra(g_k1)
		_v := cx.hir.push_extra(g_v1)
		set_h := cx.hir.add_node(HK_MAP_SET, TY_VOID, ptr_h, hex, span.clone())
		then_b := cx.emit_block_expr(TY_VOID, [set_h], span.clone())
		else_b := cx.emit_block_expr(TY_VOID, [], span.clone())
		iex := cx.hir.push_extra(then_b)
		_eb := cx.hir.push_extra(else_b)
		if_h := cx.hir.add_node(HK_IF, TY_VOID, missing, iex, span.clone())
		return cx.emit_block_expr(TY_VOID, [d_k, d_v, if_h], span)
	}

	if mname == "add_default_from" and argc == 2 {
		kh := coerce_expr(cx, args[0], kt, span.clone())
		fty := cx.hir.ty(args[1])
		tag_n := cx.hir.tags.length()
		k_id := cx.declare_compiler(f"__madf_k_{tag_n}", kt, false)
		f_id := cx.declare_compiler(f"__madf_f_{tag_n}", fty, false)
		d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kh, span.clone())
		d_f := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, f_id, args[1], span.clone())
		g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		has := cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, recv_val, g_k0, span.clone())
		missing := cx.hir.add_node(HK_NOT, TY_BOOL, has, 0, span.clone())
		g_f := cx.hir.add_node(HK_LOCAL_GET, fty, f_id, 0, span.clone())
		g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		cex := cx.hir.push_extra(1)
		_ca := cx.hir.push_extra(g_k1)
		vh := cx.hir.add_node(HK_INDIRECT_CALL, vt, g_f, cex, span.clone())
		g_k2 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
		hex := cx.hir.push_extra(g_k2)
		_v := cx.hir.push_extra(vh)
		set_h := cx.hir.add_node(HK_MAP_SET, TY_VOID, ptr_h, hex, span.clone())
		then_b := cx.emit_block_expr(TY_VOID, [set_h], span.clone())
		else_b := cx.emit_block_expr(TY_VOID, [], span.clone())
		iex := cx.hir.push_extra(then_b)
		_eb := cx.hir.push_extra(else_b)
		if_h := cx.hir.add_node(HK_IF, TY_VOID, missing, iex, span.clone())
		return cx.emit_block_expr(TY_VOID, [d_k, d_f, if_h], span)
	}

	if mname == "clear" {
		if cx.needs_close(vt) { _vl := cx.intern_list_ty(vt) }
		return cx.hir.add_node(HK_MAP_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	if mname == "remove" and argc == 1 {
		if cx.needs_close(vt) { _vl := cx.intern_list_ty(vt) }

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

			// The kept key is read from the key list again, not through `el_id`, so it
			// is copied into the result instead of moving a view of the list's element.
			__h19k := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
			__h19i := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
			__h19 := cx.hir.add_node(HK_LIST_GET, ety, __h19k, __h19i, span.clone())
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
				__h34k := cx.hir.add_node(HK_LOCAL_GET, klty, ks2_id, 0, span.clone())
				__h34i := cx.hir.add_node(
					HK_LOCAL_GET,
					TY_INT,
					idx2_id,
					0,
					span.clone(),
				)
				__h34 := cx.hir.add_node(HK_LIST_GET, ety, __h34k, __h34i, span.clone())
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
		if (mname == "map" and not cx.has_error_ty(out_et) and not hashable(cx, out_et)) {
			cx.report(
				span.clone(),
				"MS3021",
				not_hashable(
					cx,
					out_et,
					"pass a type that already implements it",
				),
			)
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
		col_file := cx.stdlib_file_id("@std/collections/collections.ms")
		col_span := Span(col_file, 0, 1)
		call_ty := if mname == "map" { out_et } else { TY_BOOL }
		__h64 := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, col_span.clone())
		call_v := cx.hir.add_node(
			HK_INDIRECT_CALL,
			call_ty,
			__h64,
			cex,
			col_span.clone(),
		)
		var step_h = HIR_NONE

		if mname == "map" {
			o_addr := cx.hir.add_node(
				HK_LOCAL_ADDR,
				out_sty,
				out_id,
				0,
				col_span.clone(),
			)
			hex := cx.hir.push_extra(call_v)
			__h65 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, col_span.clone())
			_v := cx.hir.push_extra(__h65)
			step_h = cx.hir.add_node(HK_MAP_SET, TY_VOID, o_addr, hex, col_span.clone())
		} else {
			o_addr := cx.hir.add_node(
				HK_LOCAL_ADDR,
				out_sty,
				out_id,
				0,
				col_span.clone(),
			)
			__h66k := cx.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, col_span.clone())
			__h66i := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, col_span.clone())
			__h66 := cx.hir.add_node(HK_LIST_GET, ety, __h66k, __h66i, col_span.clone())
			hex := cx.hir.push_extra(__h66)
			__h67 := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, col_span.clone())
			_v := cx.hir.push_extra(__h67)
			set_h := cx.hir.add_node(HK_MAP_SET, TY_VOID, o_addr, hex, col_span.clone())
			__h68 := cx.emit_block_expr(TY_VOID, [set_h], col_span.clone())
			ie := cx.hir.push_extra(__h68)
			_el := cx.hir.push_extra(HIR_NONE)
			step_h = cx.hir.add_node(HK_IF, TY_VOID, call_v, ie, col_span.clone())
		}

		__h69 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, col_span.clone())
		__h70 := cx.emit_int_lit(TY_INT, 1, col_span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, __h69, __h70, col_span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, col_span.clone())
		__h71 := cx.emit_block_expr(TY_VOID, [d_el, step_h, set_i], col_span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, __h71, col_span.clone())
		__h72 := cx.hir.add_node(HK_LOCAL_GET, out_sty, out_id, 0, col_span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, out_sty, __h72, 0, col_span.clone())
		body := cx.emit_block_expr(out_sty, [d_out, d_idx, d_len, wloop, fin], col_span)
		scoped := cx.wrap_inline_scope(f"Set.{mname}", col_file, span.clone(), body)
		return cx.emit_block_expr(out_sty, [d_ks, d_fn, scoped], span)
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
