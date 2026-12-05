import (
	expect_equal, expect_true from "@std/test/test.ms",

	lower_hir_with_own from "./lower.ms",
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_STRUCT_BASE,
	MOP_BRIF,
	MOP_CALL,
	MOP_DROP,
	MOP_ICONST,
	MOP_LIST_FREE_RAW,
	MOP_LOCAL_ADDR,
	MirFunc from "./mir.ms",
	verify_mir from "./verify.ms",
	HIR_NONE,
	HK_BLOCK,
	HK_CALL,
	HK_EXPR_STMT,
	HK_INT_LIT,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_RETURN,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL,
	PURITY_TOTAL,
	hir_module_new from "@hir/hir.ms",
	TY_INT, TY_STRING, TY_VOID from "@hir/types.ms",
	DropSite, FnOwnFacts, OwnResult from "@own/facts.ms",
	span_none from "@syntax/span.ms",
)

fn count_op(f MirFunc, op UInt8) Int {
	var n = 0
	for o in f.ops {
		if o == op { n += 1 }
	}
	return n
}

fn handle_hir() HirModule {
	var hir = hir_module_new()
	hir.structs = [
		HirStruct(
			id: 0,
			name: "Handle",
			field_names: ["id"],
			field_types: [TY_INT],
		)
	]

	hty := MIR_TY_STRUCT_BASE

	// func 0: fn move Handle.close() Void (does nothing; must NOT self-recurse on drop)
	close_ret := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	close_ex := hir.push_extra(close_ret)
	close_body := hir.add_node(HK_BLOCK, TY_VOID, close_ex, 1, span_none())
	hir.funcs.append(
		HirFunc(
			id: 0,
			name: "Handle__close",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["self"],
			param_types: [hty],
			ret_type: TY_VOID,
			local_names: ["self"],
			local_types: [hty],
			local_mut: [false],
			body: close_body,
			span: span_none(),
			param_modes: [1],
		)
	)

	// func 1: fn ignore(move h Handle) Void
	ret1 := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	ex1 := hir.push_extra(ret1)
	body1 := hir.add_node(HK_BLOCK, TY_VOID, ex1, 1, span_none())
	hir.funcs.append(
		HirFunc(
			id: 1,
			name: "ignore",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["h"],
			param_types: [hty],
			ret_type: TY_VOID,
			local_names: ["h"],
			local_types: [hty],
			local_mut: [false],
			body: body1,
			span: span_none(),
			param_modes: [1],
		)
	)

	// func 2: fn replace(var r Handle) Void with a reassignment scope_close on r
	get_r := hir.add_node(HK_LOCAL_GET, hty, 0, 0, span_none())
	cex := hir.push_extra(1)
	_ca := hir.push_extra(get_r)
	call_c := hir.add_node(HK_CALL, TY_VOID, 0, cex, span_none())
	close_stmt := hir.add_node(HK_EXPR_STMT, TY_VOID, call_c, 0, span_none())
	hir.scope_closes.append(close_stmt)
	hir.scope_close_locals.append(0)

	ret2 := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	ex2 := hir.push_extra(close_stmt)
	_e2 := hir.push_extra(ret2)
	body2 := hir.add_node(HK_BLOCK, TY_VOID, ex2, 2, span_none())
	hir.funcs.append(
		HirFunc(
			id: 2,
			name: "replace",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["r"],
			param_types: [hty],
			ret_type: TY_VOID,
			local_names: ["r"],
			local_types: [hty],
			local_mut: [true],
			body: body2,
			span: span_none(),
			param_is_var: [true],
			local_is_ptr: [true],
		)
	)
	return hir
}

test "move resource parameter closes on exit drop and close method does not self-recurse" {
	hir := handle_hir()
	close_ret := hir.extra[hir.lhs(hir.funcs[0].body).to_int()]
	ret1 := hir.extra[hir.lhs(hir.funcs[1].body).to_int()]
	own := OwnResult(
		diags: [],
		funcs: [
			FnOwnFacts(
				fn_id: 0,
				exit_drops: [DropSite(close_ret, 0, false)],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 1,
				exit_drops: [DropSite(ret1, 0, false)],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 2,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [false],
			),
		],
	)
	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	// Handle__close must drop self without recursively calling Handle__close.
	expect_equal(count_op(mir.funcs[0], MOP_CALL), 0)?
	expect_true(count_op(mir.funcs[0], MOP_DROP) >= 1)?

	// ignore(move h Handle) must call Handle__close on exit.
	expect_equal(count_op(mir.funcs[1], MOP_CALL), 1)?

	// replace(var r Handle) must keep its reassignment scope_close even though
	// owner_locals[0] is false.
	expect_equal(count_op(mir.funcs[2], MOP_CALL), 1)?
}

test "conditional move resource parameter guards close with drop flag branch" {
	hir := handle_hir()
	ret1 := hir.extra[hir.lhs(hir.funcs[1].body).to_int()]
	own := OwnResult(
		diags: [],
		funcs: [
			FnOwnFacts(
				fn_id: 0,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 1,
				exit_drops: [DropSite(ret1, 0, true)],
				overwrite_drops: [],
				needs_drop_flag: [true],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 2,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [false],
			),
		],
	)
	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_equal(count_op(mir.funcs[1], MOP_CALL), 1)?
	expect_true(count_op(mir.funcs[1], MOP_BRIF) >= 1)?
}

test "list and map resource closes emit valid iconst indices and pointer list_free_raw" {
	var hir = handle_hir()
	hty := MIR_TY_STRUCT_BASE
	hir.list_elems = [hty, TY_INT]
	hir.map_keys = [TY_INT]
	hir.map_vals = [hty]

	list_ty := MIR_TY_LIST_BASE
	map_ty := MIR_TY_MAP_BASE
	ret3 := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	ex3 := hir.push_extra(ret3)
	body3 := hir.add_node(HK_BLOCK, TY_VOID, ex3, 1, span_none())
	hir.funcs.append(
		HirFunc(
			id: 3,
			name: "ignore_list",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["xs"],
			param_types: [list_ty],
			ret_type: TY_VOID,
			local_names: ["xs"],
			local_types: [list_ty],
			local_mut: [false],
			body: body3,
			span: span_none(),
			param_modes: [1],
		)
	)

	ret4 := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	ex4 := hir.push_extra(ret4)
	body4 := hir.add_node(HK_BLOCK, TY_VOID, ex4, 1, span_none())
	hir.funcs.append(
		HirFunc(
			id: 4,
			name: "ignore_map",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["m"],
			param_types: [map_ty],
			ret_type: TY_VOID,
			local_names: ["m"],
			local_types: [map_ty],
			local_mut: [false],
			body: body4,
			span: span_none(),
			param_modes: [1],
		)
	)

	own := OwnResult(
		diags: [],
		funcs: [
			FnOwnFacts(
				fn_id: 0,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 1,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 2,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [false],
			),
			FnOwnFacts(
				fn_id: 3,
				exit_drops: [DropSite(ret3, 0, false)],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 4,
				exit_drops: [DropSite(ret4, 0, false)],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
		],
	)
	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	lf := mir.funcs[3]
	var saw_list_free = false

	for i in 0..lf.ops.length() {
		if lf.ops[i] == MOP_ICONST {
			expect_true(lf.a[i].to_int() < lf.ints.length())?
		}

		if lf.ops[i] == MOP_LIST_FREE_RAW {
			saw_list_free = true
			expect_equal(lf.ops[lf.a[i].to_int()], MOP_LOCAL_ADDR)?
		}
	}

	expect_true(saw_list_free)?
	expect_equal(count_op(lf, MOP_CALL), 1)?

	mf := mir.funcs[4]
	var saw_map_iconst = false

	for i in 0..mf.ops.length() {
		if mf.ops[i] == MOP_ICONST {
			saw_map_iconst = true
			expect_true(mf.a[i].to_int() < mf.ints.length())?
		}
	}

	expect_true(saw_map_iconst)?
	expect_equal(count_op(mf, MOP_CALL), 1)?
}

test "statement-end exit_drops emit MOP_DROP after HK_LOCAL_DEF" {
	var hir = handle_hir()
	hir.ints = [0]

	lit := hir.add_node(HK_INT_LIT, TY_INT, 0, 0, span_none())
	def_stmt := hir.add_node(HK_LOCAL_DEF, TY_VOID, 1, lit, span_none())
	ret_stmt := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	ex := hir.push_extra(def_stmt)
	_e := hir.push_extra(ret_stmt)
	body := hir.add_node(HK_BLOCK, TY_VOID, ex, 2, span_none())
	hir.funcs.append(
		HirFunc(
			id: 3,
			name: "drop_after_def",
			exported: false,
			is_extern: false,
			purity: PURITY_TOTAL,
			param_names: ["s"],
			param_types: [TY_STRING],
			ret_type: TY_VOID,
			local_names: ["s", "n"],
			local_types: [TY_STRING, TY_INT],
			local_mut: [false, false],
			body: body,
			span: span_none(),
			param_modes: [1],
		)
	)

	own := OwnResult(
		diags: [],
		funcs: [
			FnOwnFacts(
				fn_id: 0,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 1,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 2,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [false],
			),
			FnOwnFacts(
				fn_id: 3,
				exit_drops: [DropSite(def_stmt, 0, false)],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true, false],
			),
		],
	)
	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_equal(count_op(mir.funcs[3], MOP_DROP), 1)?
}

test "closed struct local skips move-close field and drops only unclosed fields" {
	var hir = handle_hir()
	hty := MIR_TY_STRUCT_BASE
	slot_ty := MIR_TY_STRUCT_BASE + 1
	hir.structs.append(
		HirStruct(
			id: 1,
			name: "Slot",
			field_names: ["handle", "label"],
			field_types: [hty, TY_STRING],
		)
	)
	hir.ints.append(0)

	noop := hir.add_node(HK_INT_LIT, TY_INT, 0, 0, span_none())
	close_stmt := hir.add_node(HK_EXPR_STMT, TY_VOID, noop, 0, span_none())
	ret3 := hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span_none())
	ex3 := hir.push_extra(close_stmt)
	_e := hir.push_extra(ret3)
	body3 := hir.add_node(HK_BLOCK, TY_VOID, ex3, 2, span_none())
	hir.scope_closes.append(close_stmt)
	hir.scope_close_locals.append(0)
	hir.funcs.append(
		HirFunc(
			id: 3,
			name: "drop_slot",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["slot"],
			param_types: [slot_ty],
			ret_type: TY_VOID,
			local_names: ["slot"],
			local_types: [slot_ty],
			local_mut: [false],
			body: body3,
			span: span_none(),
			param_modes: [1],
		)
	)

	own := OwnResult(
		diags: [],
		funcs: [
			FnOwnFacts(
				fn_id: 0,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 1,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
			FnOwnFacts(
				fn_id: 2,
				exit_drops: [],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [false],
			),
			FnOwnFacts(
				fn_id: 3,
				exit_drops: [DropSite(ret3, 0, false)],
				overwrite_drops: [],
				needs_drop_flag: [],
				owner_locals: [true],
			),
		],
	)
	mir := lower_hir_with_own(hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?

	var str_drops = 0
	var slot_or_handle_drops = 0
	f3 := mir.funcs[3]

	for i in 0..f3.ops.length() {
		if f3.ops[i] == MOP_DROP {
			if f3.tys[i] == TY_STRING {
				str_drops += 1
			} else if f3.tys[i] == slot_ty or f3.tys[i] == hty {
				slot_or_handle_drops += 1
			}
		}
	}

	expect_equal(str_drops, 1)?
	expect_equal(slot_or_handle_drops, 0)?
}
