import (
	expect_equal, expect_true from "@std/test/test.ms",

	MIR_TY_INT,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MirEnum,
	MirModule,
	MirStruct from "./mir.ms",
	mark_owners, type_needs_drop from "./needs_drop.ms",
)

fn record(move name String, move fields List[UInt32]) MirStruct {
	return MirStruct(name: name, field_types: fields)
}

fn struct_ty(i Int) UInt32 => MIR_TY_STRUCT_BASE + (i.to_uint32() or 0)

test "a record chain deeper than any cutoff owns when its end does" {
	var structs = [record("S0", [MIR_TY_STRING])]
	for i in 1..40 {
		structs.append(record(f"S{i}", [struct_ty(i - 1), MIR_TY_INT]))
	}

	module := MirModule(funcs: [], structs: structs)
	expect_true(type_needs_drop(module, struct_ty(39)))?

	var marked = module
	mark_owners(marked)
	expect_true(type_needs_drop(marked, struct_ty(39)))?
}

test "a record chain of plain fields owns nothing" {
	var structs = [record("S0", [MIR_TY_INT])]
	for i in 1..40 {
		structs.append(record(f"S{i}", [struct_ty(i - 1)]))
	}
	expect_equal(
		type_needs_drop(MirModule(funcs: [], structs: structs), struct_ty(39)),
		false,
	)?
}

test "records that refer to each other through optionals are decided exactly" {
	// A has an optional B and B an optional A; neither holds anything owned.
	plain := MirModule(
		funcs: [],
		structs: [
			record("A", [MIR_TY_NULLABLE_BASE + struct_ty(1)]),
			record("B", [MIR_TY_NULLABLE_BASE + struct_ty(0)]),
		],
	)
	expect_equal(type_needs_drop(plain, struct_ty(0)), false)?

	// The same pair where B also holds a string: both own, through the cycle.
	owned := MirModule(
		funcs: [],
		structs: [
			record("A", [MIR_TY_NULLABLE_BASE + struct_ty(1)]),
			record(
				"B",
				[MIR_TY_NULLABLE_BASE + struct_ty(0), MIR_TY_STRING],
			),
		],
	)
	expect_true(type_needs_drop(owned, struct_ty(0)))?
	expect_true(type_needs_drop(owned, struct_ty(1)))?
}

test "a view field does not make its holder own" {
	st := MirStruct(name: "V", field_types: [MIR_TY_STRING], field_looks: [true])
	expect_equal(
		type_needs_drop(MirModule(funcs: [], structs: [st]), struct_ty(0)),
		false,
	)?
}

test "a boxed enum owns even with no owned payload" {
	en := MirEnum(
		name: "E",
		flat_field_types: [MIR_TY_INT],
		case_flat_offsets: [0],
		boxed: true,
	)
	module := MirModule(funcs: [], enums: [en])
	expect_true(type_needs_drop(module, 10000))?
}

test "a boxed optional owns its block even when the payload is plain" {
	module := MirModule(
		funcs: [],
		structs: [
			record(
				"Node",
				[MIR_TY_INT, MIR_TY_NULLABLE_BASE + struct_ty(0)],
			)
		],
		boxed_opts: [struct_ty(0)],
	)
	expect_true(type_needs_drop(module, struct_ty(0)))?
}
