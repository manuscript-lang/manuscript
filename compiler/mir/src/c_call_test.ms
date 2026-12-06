import (
	expect_equal from "@std/test/test.ms",

	C_ABI_AAPCS64,
	C_ABI_APPLE_ARM64,
	C_ABI_SYSV,
	C_ABI_WIN64,
	C_EXT_NONE,
	C_EXT_SIGN,
	C_EXT_ZERO,
	C_PART_F32,
	C_PART_F64,
	C_PART_I16,
	C_PART_I32,
	C_PART_I64,
	C_PART_I8,
	C_PASS_ADDRESS,
	C_PASS_SRET,
	c_classify,
	c_ext,
	c_layout,
	c_operand_order from "./c_call.ms",
	MIR_TY_BOOL,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new from "./mir.ms",
)

test "a C callee gets narrow integers and Bool widened by the caller" {
	expect_equal(c_ext(MIR_TY_INT8), C_EXT_SIGN)?
	expect_equal(c_ext(MIR_TY_INT16), C_EXT_SIGN)?
	expect_equal(c_ext(MIR_TY_UINT8), C_EXT_ZERO)?
	expect_equal(c_ext(MIR_TY_UINT16), C_EXT_ZERO)?
	expect_equal(c_ext(MIR_TY_BOOL), C_EXT_ZERO)?
	expect_equal(c_ext(MIR_TY_INT32), C_EXT_NONE)?
	expect_equal(c_ext(MIR_TY_INT), C_EXT_NONE)?
}

fn c_struct(move name String, move fields List[UInt32]) MirStruct {
	return MirStruct(name: name, field_types: fields, c_struct: true)
}

fn extern_fn(move params List[UInt32], ret UInt32) MirFunc {
	var f = mir_func_new("f", false, params.length().to_uint32() or 0, params, ret)
	f.is_extern = true
	f.c_abi = true
	return f
}

// `Pair32 { a, b Int32 }`, `Point { x, y Float }`, `Mixed { n Int32; f Float32 }`,
// `Pair64 { a, b Int }` and `Nested { p Pair32; t Int8 }`.
fn shapes() MirModule {
	var module = MirModule(funcs: [])
	module.structs = [
		c_struct("Pair32", [MIR_TY_INT32, MIR_TY_INT32]),
		c_struct("Point", [MIR_TY_FLOAT64, MIR_TY_FLOAT64]),
		c_struct("Mixed", [MIR_TY_INT32, MIR_TY_FLOAT32]),
		c_struct("Pair64", [MIR_TY_INT, MIR_TY_INT]),
		c_struct("Nested", [MIR_TY_STRUCT_BASE, MIR_TY_INT8]),
	]
	return module
}

test "a C struct is laid out as C lays it out" {
	module := shapes()
	nested := c_layout(module, MIR_TY_STRUCT_BASE + 4)
	expect_equal(nested.size, 12)?
	expect_equal(nested.align, 4)?
	expect_equal(nested.offsets, [0, 4, 8])?

	mixed := c_layout(module, MIR_TY_STRUCT_BASE + 2)
	expect_equal(mixed.leaves, [C_PART_I32, C_PART_F32])?
}

test "System V puts a struct that no longer fits on the stack, and a later operand takes the free register" {
	module := shapes()
	ints := (0..5).map(unused => MIR_TY_INT)
	var params = ints.clone()
	params.append(MIR_TY_STRUCT_BASE + 3)
	params.append(MIR_TY_INT)
	params.append(MIR_TY_STRUCT_BASE + 2)

	sig := c_classify(module, extern_fn(params, MIR_TY_STRUCT_BASE + 1), C_ABI_SYSV)
	expect_equal(sig.params[5].memory, true)?
	expect_equal(sig.params[5].parts, [C_PART_I64, C_PART_I64])?
	expect_equal(sig.params[6].memory, false)?
	expect_equal(sig.params[7].memory, true)?
	expect_equal(sig.free_ints, 0)?
	expect_equal(sig.free_floats, 8)?
	expect_equal(c_operand_order(sig), [0, 1, 2, 3, 4, 6, -1, 5, 7])?
	expect_equal(sig.ret.parts, [C_PART_F64, C_PART_F64])?
}

test "AAPCS64 passes a float aggregate in float registers and leaves registers a struct does not fit" {
	module := shapes()
	sig := c_classify(
		module,
		extern_fn(
			[MIR_TY_STRUCT_BASE + 1, MIR_TY_STRUCT_BASE + 3],
			MIR_TY_STRUCT_BASE + 3,
		),
		C_ABI_AAPCS64,
	)
	expect_equal(sig.params[0].parts, [C_PART_F64, C_PART_F64])?
	expect_equal(sig.params[1].parts, [C_PART_I64, C_PART_I64])?
	expect_equal(sig.ret.parts, [C_PART_I64, C_PART_I64])?

	var params = (0..7).map(unused => MIR_TY_INT)
	params.append(MIR_TY_STRUCT_BASE + 3)
	params.append(MIR_TY_INT)

	late := c_classify(module, extern_fn(params, MIR_TY_VOID), C_ABI_AAPCS64)
	expect_equal(late.params[7].memory, true)?
	expect_equal(late.params[8].memory, true)?

	// x7 stays unused: a filler takes it, so the struct and `h` land on the stack.
	expect_equal(late.free_ints, 1)?
	expect_equal(late.free_floats, 8)?
	expect_equal(c_operand_order(late), [0, 1, 2, 3, 4, 5, 6, -1, 7, 8])?
}

test "Apple arm64 passes a float aggregate on the stack as its members" {
	var module = shapes()
	module.structs.append(
		c_struct("Flat3", [MIR_TY_FLOAT32, MIR_TY_FLOAT32, MIR_TY_FLOAT32])
	)

	var params = (0..7).map(unused => MIR_TY_FLOAT64)
	params.append(MIR_TY_STRUCT_BASE + 5)
	params.append(MIR_TY_FLOAT32)

	f := extern_fn(params, MIR_TY_VOID)
	apple := c_classify(module, f, C_ABI_APPLE_ARM64)
	expect_equal(apple.params[7].memory, true)?
	expect_equal(apple.params[7].parts, [C_PART_F32, C_PART_F32, C_PART_F32])?
	expect_equal(apple.free_floats, 1)?

	linux := c_classify(module, f, C_ABI_AAPCS64)
	expect_equal(linux.params[7].parts, [C_PART_I64, C_PART_I64])?
}

test "Win64 passes only 1, 2, 4 and 8 byte structs in a register" {
	module := shapes()
	sig := c_classify(
		module,
		extern_fn(
			[MIR_TY_STRUCT_BASE, MIR_TY_STRUCT_BASE + 1],
			MIR_TY_STRUCT_BASE + 3,
		),
		C_ABI_WIN64,
	)
	expect_equal(sig.params[0].parts, [C_PART_I64])?
	expect_equal(sig.params[1].pass, C_PASS_ADDRESS)?
	expect_equal(sig.ret.pass, C_PASS_SRET)?
	expect_equal(c_operand_order(sig), [0, 1])?
}

test "Apple arm64 packs spilled non-HFA structs at their natural alignment and size" {
	var module = shapes()

	// 3 bytes (align 1), 6 bytes (align 2), 12 bytes (align 4).
	module.structs.append(c_struct("Tiny3", [MIR_TY_INT8, MIR_TY_INT8, MIR_TY_INT8]))
	module.structs.append(
		c_struct("ThreeShort", [MIR_TY_INT16, MIR_TY_INT16, MIR_TY_INT16])
	)
	module.structs.append(
		c_struct("Triple", [MIR_TY_INT32, MIR_TY_INT32, MIR_TY_INT32])
	)

	var params = (0..8).map(unused => MIR_TY_INT)
	params.append(MIR_TY_STRUCT_BASE + 5)
	params.append(MIR_TY_STRUCT_BASE + 6)
	params.append(MIR_TY_STRUCT_BASE + 7)

	f := extern_fn(params, MIR_TY_VOID)
	apple := c_classify(module, f, C_ABI_APPLE_ARM64)
	expect_equal(apple.params[8].memory, true)?
	expect_equal(apple.params[8].parts, [C_PART_I8, C_PART_I8, C_PART_I8])?
	expect_equal(apple.params[8].part_offsets, [0, 1, 2])?
	expect_equal(apple.params[9].parts, [C_PART_I16, C_PART_I16, C_PART_I16])?
	expect_equal(apple.params[9].part_offsets, [0, 2, 4])?
	expect_equal(apple.params[10].parts, [C_PART_I32, C_PART_I32, C_PART_I32])?
	expect_equal(apple.params[10].part_offsets, [0, 4, 8])?

	linux := c_classify(module, f, C_ABI_AAPCS64)
	expect_equal(linux.params[8].parts, [C_PART_I64])?
	expect_equal(linux.params[9].parts, [C_PART_I64])?
	expect_equal(linux.params[10].parts, [C_PART_I64, C_PART_I64])?
}
