import (
	expect_equal, expect_true from "@std/test/test.ms",

	display_source_file from "./display.ms",
	lower_hir from "./lower.ms",
	MIR_TY_BYTES,
	MIR_TY_ENUM_BASE,
	MIR_TY_INT,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT8,
	MirEnum,
	MirModule,
	MirStruct,
	find_concrete_method,
	is_boxed_enum,
	is_int_record,
	list_elem_ty,
	map_or_set_idx from "./mir.ms",
	print_mir from "./print.ms",
	verify_mir from "./verify.ms",
	check_ast from "@hir/check.ms",
	parse from "@syntax/parser.ms",
)

test "lowers HIR to verified MIR and prints canonical text" {
	src := """
		fn add(a Int, b Int) Int => a + b

		fn main() Int {
			var acc = 0
			var i = 0
			while i < 5 {
				acc += add(i, 1)
				i += 1
			}
			return acc
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	errs := verify_mir(mir)
	expect_equal(errs.length(), 0)?

	text := print_mir(mir)
	expect_true(text.contains("add.chk"))?
	expect_true(text.contains("call @add"))?
}

test "lowers for-range, break, continue, value if, and extern fn" {
	src := """
		extern fn labs(x Int) Int

		fn main() Int {
			var acc = 0
			for i in 0..10 {
				if i == 3 { continue }
				if i == 8 { break }
				acc += if i % 2 == 0 { i * 10 } else { i }
			}
			return labs(-acc)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	mir := lower_hir(hir)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(mir.funcs[0].is_extern)?
}

test "display_source_file preserves @std paths and strips user directories" {
	expect_equal(display_source_file("@std/math/math.ms"), "@std/math/math.ms")?
	expect_equal(
		display_source_file("/repo/src/stdlib/math/math.ms"),
		"@std/math/math.ms",
	)?
	expect_equal(display_source_file("C:\\repo\\src\\stdlib\\core.ms"), "@std/core.ms")?
	expect_equal(display_source_file("/tmp/user/main.ms"), "main.ms")?
}

test "shared type-table helpers read the module's tables and stay in range" {
	var m = MirModule([])
	m.structs.append(MirStruct("Duration", [MIR_TY_INT]))
	m.structs.append(MirStruct("Pair", [MIR_TY_INT, MIR_TY_INT]))
	m.list_elems.append(MIR_TY_STRING)
	expect_equal(map_or_set_idx(MIR_TY_MAP_BASE + 3), 3)?
	expect_equal(map_or_set_idx(MIR_TY_SET_BASE + 2), 2)?
	expect_equal(
		map_or_set_idx(MIR_TY_PROMISE_BASE - 1),
		(MIR_TY_PROMISE_BASE - 1 - MIR_TY_SET_BASE).to_int(),
	)?
	expect_equal(list_elem_ty(m, MIR_TY_BYTES), MIR_TY_UINT8)?
	expect_equal(list_elem_ty(m, MIR_TY_LIST_BASE), MIR_TY_STRING)?
	expect_equal(list_elem_ty(m, MIR_TY_LIST_BASE + 9), MIR_TY_INT)?
	expect_true(is_int_record(m, MIR_TY_STRUCT_BASE))?
	expect_true(not is_int_record(m, MIR_TY_STRUCT_BASE + 1))?
	expect_true(not is_int_record(m, MIR_TY_STRUCT_BASE + 7))?
	expect_true(not is_int_record(m, MIR_TY_INT))?
	expect_true(not is_boxed_enum(m, MIR_TY_ENUM_BASE))?
	expect_true(not is_boxed_enum(m, MIR_TY_STRUCT_BASE))?
	expect_equal(find_concrete_method(m, "none"), -1)?
}
