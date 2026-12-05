import (
	expect_equal, expect_true from "@std/test/test.ms",

	is_desc_kind, shape_addr_in_param from "./described.ms",
	MIR_TY_INT,
	MIR_TY_LIST_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MirModule,
	MirStruct from "./mir.ms",
	SHAPE_MAGIC,
	SK_LIST,
	SK_RECORD,
	ShapeBuild,
	image_bytes,
	shape_json_hook,
	shape_of,
	shape_text_hook,
	wants_descriptor from "./shape_image.ms",
	NS_ADDR_IN,
	NS_OUT_SCALAR,
	NS_SHAPE,
	NS_VALUE_DESC from "@natives/native_sig_types.ms",
)

test "shape_image builds target-independent record and list shape images" {
	list_int := MIR_TY_LIST_BASE
	module := MirModule(
		funcs: [],
		list_elems: [MIR_TY_INT],
		structs: [
			MirStruct(
				name: "Row",
				field_names: ["id", "name", "scores"],
				field_types: [MIR_TY_INT, MIR_TY_STRING, list_int],
			)
		],
	)
	var b = ShapeBuild(
		shapes: [],
		members: [],
		strings: [],
		names: Map[String, Int](),
		index: Map[Int, Int](),
	)
	root := shape_of(module, b, MIR_TY_STRUCT_BASE)
	expect_equal(b.shapes[root].kind, SK_RECORD)?
	expect_equal(b.shapes[root].count, 3)?
	expect_equal(b.members.length(), 3)?

	list_idx := b.index.get(list_int.to_int()) or -1
	expect_true(list_idx >= 0)?
	expect_equal(b.shapes[list_idx].kind, SK_LIST)?
	expect_true(wants_descriptor(b, list_idx))?

	bytes := image_bytes(b, root)

	// Header is 32 bytes starting with little-endian SHAPE_MAGIC.
	expect_true(bytes.length() > 32)?

	magic := bytes[0] + bytes[1] * 256 + bytes[2] * 65536 + bytes[3] * 16777216
	expect_equal(magic, SHAPE_MAGIC)?
}

test "is_desc_kind recognizes NS_SHAPE alongside NS_VALUE_DESC" {
	expect_true(is_desc_kind(NS_VALUE_DESC))?
	expect_true(is_desc_kind(NS_SHAPE))?
	expect_true(not is_desc_kind(NS_ADDR_IN))?
}

test "shape_image sets text and json hook flags and locates NS_ADDR_IN param" {
	module := MirModule(
		funcs: [],
		structs: [
			MirStruct(
				name: "Money",
				field_names: ["cents"],
				field_types: [MIR_TY_INT],
				text_hook_fn: 3,
				json_hook_fn: 4,
			)
		],
	)
	var b = ShapeBuild()
	root := shape_of(module, b, MIR_TY_STRUCT_BASE)
	expect_equal(b.shapes[root].flags, 12)?
	expect_equal(shape_text_hook(module, MIR_TY_STRUCT_BASE), 3)?
	expect_equal(shape_json_hook(module, MIR_TY_STRUCT_BASE), 4)?
	expect_equal(shape_addr_in_param([NS_SHAPE, NS_ADDR_IN]), 0)?
	expect_equal(shape_addr_in_param([NS_OUT_SCALAR, NS_SHAPE, NS_ADDR_IN]), 1)?
}
