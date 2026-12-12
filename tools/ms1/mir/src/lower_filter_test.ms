import (
	expect_equal, expect_true from "@std/test/test.ms",

	lower_hir from "./lower.ms",
	MIR_TY_LIST_BASE,
	MIR_TY_STRUCT_BASE,
	MOP_LIST_APPEND,
	MOP_VALUE_COPY,
	MirFunc from "./mir.ms",
	verify_mir from "./verify.ms",
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_LIST_FILTER,
	HK_LOCAL_GET,
	HK_RETURN,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_TOTAL,
	hir_module_new from "@hir/hir.ms",
	TY_BOOL, TY_INT, TY_STRING, TY_VOID from "@hir/types.ms",
	span_none from "@syntax/span.ms",
)

fn build_filter_hir(elem_ty UInt32, structs List[HirStruct]) HirModule {
	var hir = hir_module_new()
	hir.structs = structs
	hir.list_elems.append(elem_ty)

	list_ty := MIR_TY_LIST_BASE
	list_get := hir.add_node(HK_LOCAL_GET, list_ty, 0, 0, span_none())
	pred := hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span_none())
	ex := hir.push_extra(list_get)
	void hir.push_extra(pred)

	flt := hir.add_node(HK_LIST_FILTER, list_ty, 1, ex, span_none())
	ret := hir.add_node(HK_RETURN, TY_VOID, flt, 0, span_none())
	bex := hir.push_extra(ret)
	body := hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span_none())
	hir.funcs.append(HirFunc(
		0, "keep", false, false, PURITY_TOTAL, ["xs"], [list_ty], list_ty,
		["xs", "item"], [list_ty, elem_ty], [false, false], body, span_none()
	))
	return hir
}

fn count_op(f &MirFunc, op UInt8) Int {
	var n = 0
	for o in f.ops {
		if o == op { n += 1 }
	}
	return n
}

fn has_copied_list_append(f &MirFunc) Bool {
	for i in 0..f.ops.length().to_int_wrapping() {
		if f.ops[i] != MOP_LIST_APPEND { continue }

		val := f.b[i].to_int()
		if (
			val > 0 and val < f.ops.length().to_int_wrapping()
			and f.ops[val] == MOP_VALUE_COPY
		) {
			return true
		}
	}

	return false
}

test "list filter copies String elements before appending" {
	mir := lower_hir(build_filter_hir(TY_STRING, []))
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(has_copied_list_append(mir.funcs[0]))?
}

test "list filter copies struct elements with owned fields before appending" {
	order := HirStruct(0, "Order", ["id", "status"], [TY_INT, TY_STRING])
	mir := lower_hir(build_filter_hir(MIR_TY_STRUCT_BASE, [order]))
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(has_copied_list_append(mir.funcs[0]))?
}

test "list filter does not copy scalar Int elements" {
	mir := lower_hir(build_filter_hir(TY_INT, []))
	expect_equal(verify_mir(mir).length(), 0)?
	expect_equal(count_op(mir.funcs[0], MOP_VALUE_COPY), 0)?
	expect_equal(count_op(mir.funcs[0], MOP_LIST_APPEND), 1)?
}
