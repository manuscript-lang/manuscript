import (
	expect_equal from "@std/test/test.ms",

	MIR_TY_BOOL,
	MIR_TY_INT,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MirModule,
	MirStruct from "@mir/mir.ms",
	layout_of from "@mir/shape_image.ms",
)

test "layout follows LLVM natural alignment" {
	module := MirModule(
		funcs: [],
		structs: [
			MirStruct(
				name: "S",
				field_types: [MIR_TY_BOOL, MIR_TY_INT, MIR_TY_STRING],
			)
		],
	)
	s := layout_of(module, MIR_TY_STRUCT_BASE)
	expect_equal(s.size, 32)?
	expect_equal(s.align, 8)?

	opt := layout_of(module, MIR_TY_NULLABLE_BASE + MIR_TY_INT)
	expect_equal(opt.size, 16)?

	flag := layout_of(module, MIR_TY_NULLABLE_BASE + MIR_TY_BOOL)
	expect_equal(flag.size, 2)?
}
