import (
	expect_equal, expect_true from "@std/test/test.ms",

	is_raw_record, kind_span, result_in_place from "./described.ms",
	MIR_TY_INT,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MirModule,
	MirStruct from "./mir.ms",
	NS_ADDR_IN,
	NS_ADDR_MUT,
	NS_ERR_SLOT,
	NS_HAS_RAW,
	NS_SHAPE,
	NS_STR_IN,
	NS_STR_MUT,
	NS_VALUE from "@natives/native_sig_types.ms",
)

test "is_raw_record and kind_span measure plain, nullable, and raw-record params" {
	opt_int := MIR_TY_NULLABLE_BASE + MIR_TY_INT
	limits_ty := MIR_TY_STRUCT_BASE
	mod := MirModule(
		funcs: [],
		structs: [
			MirStruct(
				name: "Limits",
				field_names: ["max_bytes", "max_depth", "max_values"],
				field_types: [opt_int, opt_int, opt_int],
			)
		],
	)
	kinds := [
		NS_SHAPE, NS_STR_IN, NS_HAS_RAW, NS_VALUE, NS_HAS_RAW, NS_VALUE, NS_HAS_RAW,
		NS_VALUE, NS_VALUE, NS_ADDR_MUT, NS_ERR_SLOT
	]
	limit := 9
	expect_true(not is_raw_record(kinds, 1, limit, MIR_TY_STRING))?
	expect_true(not is_raw_record(kinds, 2, limit, opt_int))?
	expect_true(is_raw_record(kinds, 2, limit, limits_ty))?
	expect_true(not is_raw_record(kinds, 9, limit, limits_ty))?
	expect_equal(kind_span(mod, kinds, 1, limit, MIR_TY_STRING), 1)?
	expect_equal(kind_span(mod, kinds, 2, limit, opt_int), 2)?
	expect_equal(kind_span(mod, kinds, 2, limit, limits_ty), 6)?
	expect_equal(kind_span(mod, kinds, 8, limit, MIR_TY_INT), 1)?
	expect_equal(kind_span(mod, kinds, 9, limit, limits_ty), 0)?
}

test "result_in_place distinguishes NS_STR_MUT from NS_ERR_SLOT" {
	expect_true(result_in_place([NS_SHAPE, NS_ADDR_IN, NS_VALUE, NS_STR_MUT]))?
	expect_true(not result_in_place([NS_SHAPE, NS_STR_IN, NS_ADDR_MUT, NS_ERR_SLOT]))?
	expect_true(not result_in_place([]))?
}
