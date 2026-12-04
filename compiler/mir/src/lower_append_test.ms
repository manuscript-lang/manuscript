import (
	expect_equal, expect_true from "@std/test/test.ms",

	lower_hir_with_own from "./lower.ms",
	MIR_TY_LIST_BASE,
	MIR_TY_STRUCT_BASE,
	MOP_LIST_APPEND,
	MOP_LIST_CLONE,
	MOP_VALUE_COPY,
	MirFunc from "./mir.ms",
	verify_mir from "./verify.ms",
	HK_BLOCK,
	HK_LIST_APPEND,
	HK_LOCAL_ADDR,
	HK_LOCAL_GET,
	HK_RETURN,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_TOTAL,
	hir_module_new from "@hir/hir.ms",
	TY_INT, TY_STRING, TY_VOID from "@hir/types.ms",
	FnOwnFacts, OwnResult from "@own/facts.ms",
	span_none from "@syntax/span.ms",
)

type AppendFixture {
	hir HirModule
	append_node UInt32
}

fn build_append_hir(
	elem_ty UInt32,
	move list_elems List[UInt32],
	move structs List[HirStruct],
) AppendFixture {
	var hir = hir_module_new()
	hir.structs = structs
	hir.list_elems = list_elems

	out_idx := (hir.list_elems.length() - 1).to_uint32() or 0
	out_ty := MIR_TY_LIST_BASE + out_idx
	out_addr := hir.add_node(HK_LOCAL_ADDR, out_ty, 0, 0, span_none())
	item_get := hir.add_node(HK_LOCAL_GET, elem_ty, 1, 0, span_none())
	append_node := hir.add_node(
		HK_LIST_APPEND,
		TY_VOID,
		out_addr,
		item_get,
		span_none(),
	)
	out_get := hir.add_node(HK_LOCAL_GET, out_ty, 0, 0, span_none())
	ret := hir.add_node(HK_RETURN, TY_VOID, out_get, 0, span_none())
	bex := hir.push_extra(append_node)
	_r := hir.push_extra(ret)
	body := hir.add_node(HK_BLOCK, TY_VOID, bex, 2, span_none())
	hir.funcs.append(
		HirFunc(
			0,
			"push_item",
			false,
			false,
			PURITY_TOTAL,
			["out", "item"],
			[out_ty, elem_ty],
			out_ty,
			["out", "item"],
			[out_ty, elem_ty],
			[true, false],
			body,
			span_none(),
		)
	)
	return AppendFixture(hir, append_node)
}

fn count_op(f MirFunc, op UInt8) Int {
	var n = 0
	for o in f.ops {
		if o == op { n += 1 }
	}
	return n
}

fn append_feeds_from(f MirFunc, op UInt8) Bool {
	for i in 0..f.ops.length() {
		if f.ops[i] != MOP_LIST_APPEND { continue }

		val := f.b[i].to_int()
		if val > 0 and val < f.ops.length() and f.ops[val] == op {
			return true
		}
	}

	return false
}

test "list append in copy_nodes clones list element before MOP_LIST_APPEND" {
	// list_elems[0] = Int -> List[Int] is MIR_TY_LIST_BASE
	// list_elems[1] = List[Int] -> List[List[Int]] is MIR_TY_LIST_BASE + 1
	fx := build_append_hir(MIR_TY_LIST_BASE, [TY_INT, MIR_TY_LIST_BASE], [])
	own := OwnResult(
		[FnOwnFacts(0, [], [], [false, false], copy_nodes: [fx.append_node])],
		[],
	)
	mir := lower_hir_with_own(fx.hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(append_feeds_from(mir.funcs[0], MOP_LIST_CLONE))?
}

test "list append in copy_nodes copies struct element before MOP_LIST_APPEND" {
	order := HirStruct(0, "Order", ["id", "name"], [TY_INT, TY_STRING])
	fx := build_append_hir(MIR_TY_STRUCT_BASE, [MIR_TY_STRUCT_BASE], [order])
	own := OwnResult(
		[FnOwnFacts(0, [], [], [false, false], copy_nodes: [fx.append_node])],
		[],
	)
	mir := lower_hir_with_own(fx.hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(append_feeds_from(mir.funcs[0], MOP_VALUE_COPY))?
}

test "list append not in copy_nodes moves without cloning" {
	fx := build_append_hir(MIR_TY_LIST_BASE, [TY_INT, MIR_TY_LIST_BASE], [])
	own := OwnResult([FnOwnFacts(0, [], [], [false, false])], [])
	mir := lower_hir_with_own(fx.hir, own, true)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_equal(count_op(mir.funcs[0], MOP_LIST_CLONE), 0)?
	expect_equal(count_op(mir.funcs[0], MOP_VALUE_COPY), 0)?
	expect_equal(count_op(mir.funcs[0], MOP_LIST_APPEND), 1)?
}
