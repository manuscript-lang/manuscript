import (
	expect_equal, expect_true from "@std/test/test.ms",

	read_ends from "./lifetimes.ms",
	MIR_TY_INT,
	MIR_TY_STRUCT_BASE,
	MOP_FIELD_GET,
	MOP_JMP,
	MOP_LOCAL_LOAD,
	MOP_RET,
	MirFunc,
	mir_func_new from "./mir.ms",
	span_none from "@syntax/span.ms",
)

// Loads a record twice and reads one field of each; `keep` returns the second load.
fn two_loads(keep Bool) MirFunc {
	pair := MIR_TY_STRUCT_BASE
	var f = mir_func_new("loads", false, 0, [pair], MIR_TY_INT)
	b := f.new_block()
	first := f.emit(b, MOP_LOCAL_LOAD, pair, 0, 0, span_none())
	field := f.push_extra(0)
	void f.emit(b, MOP_FIELD_GET, MIR_TY_INT, first, field, span_none())

	second := f.emit(b, MOP_LOCAL_LOAD, pair, 0, 0, span_none())
	x := f.emit(b, MOP_FIELD_GET, MIR_TY_INT, second, field, span_none())

	if keep {
		f.terminate(b, MOP_RET, second, 0, span_none())
	} else {
		f.terminate(b, MOP_RET, x, 0, span_none())
	}

	return f
}

fn load_ids(f MirFunc) List[Int] {
	var out = List[Int]()
	for i in 0..f.ops.length() {
		if f.ops[i] == MOP_LOCAL_LOAD { out.append(i) }
	}
	return out
}

test "a copy read only by its field reads is given back after the last one" {
	f := two_loads(false)
	ends := read_ends(f)
	loads := load_ids(f)

	// The first load is read by the field read right after it: the first and the second
	// copy can share a slot because the first is dead before the second is made.
	expect_true(ends[loads[0]] >= 0)?
	expect_true(ends[loads[0]] < ends[loads[1]])?
}

test "a copy a terminator returns is never given back" {
	f := two_loads(true)
	ends := read_ends(f)
	loads := load_ids(f)
	expect_equal(ends[loads[1]], -1)?
}

test "a copy read in another block is never given back" {
	pair := MIR_TY_STRUCT_BASE
	var f = mir_func_new("cross", false, 0, [pair], MIR_TY_INT)
	first := f.new_block()
	next := f.new_block()
	loaded := f.emit(first, MOP_LOCAL_LOAD, pair, 0, 0, span_none())
	f.terminate(first, MOP_JMP, next, 0, span_none())

	field := f.push_extra(0)
	x := f.emit(next, MOP_FIELD_GET, MIR_TY_INT, loaded, field, span_none())
	f.terminate(next, MOP_RET, x, 0, span_none())
	expect_equal(read_ends(f)[loaded.to_int()], -1)?
}

test "a copy read twice by one instruction is counted once at its position" {
	// `field.get` of a field that is itself a record, read twice by two later reads: the
	// copy ends at the later one.
	pair := MIR_TY_STRUCT_BASE
	var f = mir_func_new("twice", false, 0, [pair], MIR_TY_INT)
	b := f.new_block()
	loaded := f.emit(b, MOP_LOCAL_LOAD, pair, 0, 0, span_none())
	field := f.push_extra(0)
	void f.emit(b, MOP_FIELD_GET, MIR_TY_INT, loaded, field, span_none())

	last := f.emit(b, MOP_FIELD_GET, MIR_TY_INT, loaded, field, span_none())
	f.terminate(b, MOP_RET, last, 0, span_none())

	got := read_ends(f)[loaded.to_int()]
	expect_true(got >= 0)?
	expect_equal(got, 2)?
}
