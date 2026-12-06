import (
	expect_equal from "@std/test/test.ms",

	boxed_opts from "./boxing.ms",
	MIR_TY_INT,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_STRUCT_BASE,
	MirModule,
	MirStruct from "./mir.ms",
)

fn record(move name String, move fields List[UInt32]) MirStruct {
	return MirStruct(name: name, field_types: fields)
}

// `type Node { key Int; next Node? }`, a record holding another record's optional, and
// a record with no cycle.
test "an optional that contains itself is boxed" {
	node := MIR_TY_STRUCT_BASE
	var module = MirModule(funcs: [])
	module.structs = [
		record("Node", [MIR_TY_INT, MIR_TY_NULLABLE_BASE + node]),
		record("Holder", [MIR_TY_NULLABLE_BASE + node]),
		record("Plain", [MIR_TY_INT, MIR_TY_NULLABLE_BASE + MIR_TY_INT]),
	]
	expect_equal(boxed_opts(module), [node])?
}

// Two records that hold each other's optional: one of the two optionals is boxed, the
// first in canonical alphabetical order, regardless of declaration order.
test "a cycle through two records boxes one optional" {
	a := MIR_TY_STRUCT_BASE
	b := MIR_TY_STRUCT_BASE + 1
	var module = MirModule(funcs: [])
	module.structs = [
		record("A", [MIR_TY_NULLABLE_BASE + b]),
		record("B", [MIR_TY_NULLABLE_BASE + a]),
	]
	expect_equal(boxed_opts(module), [a])?

	// Reversed declaration order still boxes "A" (now at index 1).
	var rev = MirModule(funcs: [])
	rev.structs = [
		record("B", [MIR_TY_NULLABLE_BASE + b]),
		record("A", [MIR_TY_NULLABLE_BASE + a]),
	]
	expect_equal(boxed_opts(rev), [b])?
}
