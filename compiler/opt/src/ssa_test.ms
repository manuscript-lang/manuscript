import (
	expect_equal, expect_true from "@std/test/test.ms",

	promote_locals from "./ssa.ms",
	MIR_TY_BOOL,
	MIR_TY_INT,
	MOP_ADD,
	MOP_CMP_LT,
	MOP_ICONST,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_RET,
	MirFunc,
	MirModule,
	block_param_count,
	mir_func_new from "@mir/mir.ms",
	print_mir from "@mir/print.ms",
	verify_mir from "@mir/verify.ms",
)

// `fn sum_to(n Int) Int` with its counter (l1) and total (l2) in locals; `addr` makes the
// total's address taken.
fn sum_loop(addr Bool) MirFunc {
	var f = mir_func_new(
		"sum_to",
		true,
		1,
		[MIR_TY_INT, MIR_TY_INT, MIR_TY_INT],
		MIR_TY_INT,
	)
	sp := f.spans[0].clone()
	entry := f.new_block()
	head := f.new_block()
	body := f.new_block()
	done := f.new_block()
	zero := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, sp.clone())
	void f.emit(entry, MOP_LOCAL_STORE, 0, 1, zero, sp.clone())
	void f.emit(entry, MOP_LOCAL_STORE, 0, 2, zero, sp.clone())
	if addr {
		void f.emit(entry, MOP_LOCAL_ADDR, MIR_TY_INT, 2, 0, sp.clone())
	}
	f.terminate(entry, 40, head, 0, sp.clone())

	i := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	n := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, sp.clone())
	more := f.emit(head, MOP_CMP_LT, MIR_TY_BOOL, i, n, sp.clone())
	ex := f.push_extra(body)
	void f.push_extra(done)
	f.terminate(head, 41, more, ex, sp.clone())

	i2 := f.emit(body, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	t := f.emit(body, MOP_LOCAL_LOAD, MIR_TY_INT, 2, 0, sp.clone())
	one := f.emit(body, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	next := f.emit(body, MOP_ADD, MIR_TY_INT, i2, one, sp.clone())
	sum := f.emit(body, MOP_ADD, MIR_TY_INT, t, i2, sp.clone())
	void f.emit(body, MOP_LOCAL_STORE, 0, 1, next, sp.clone())
	void f.emit(body, MOP_LOCAL_STORE, 0, 2, sum, sp.clone())
	f.terminate(body, 40, head, 0, sp.clone())

	total := f.emit(done, MOP_LOCAL_LOAD, MIR_TY_INT, 2, 0, sp.clone())
	f.terminate(done, MOP_RET, total, 0, sp)
	return f
}

fn count_op(f MirFunc, op UInt8, local UInt32) Int {
	var n = 0
	for blk in f.blocks {
		for id in blk.insts {
			if f.ops[id.to_int()] == op and f.a[id.to_int()] == local { n += 1 }
		}
	}
	return n
}

test "a counter and a total become block parameters of the loop header" {
	var f = sum_loop(false)
	promote_locals(f)

	m := MirModule(funcs: [f.clone()])
	expect_equal(verify_mir(m).length(), 0)?
	expect_equal(block_param_count(f, 1), 2)?
	expect_equal(count_op(f, MOP_LOCAL_LOAD, 1), 0)?
	expect_equal(count_op(f, MOP_LOCAL_STORE, 2), 0)?
	expect_true(print_mir(m).contains("bb1(v"))?
}

test "a local whose address is taken stays a slot" {
	var f = sum_loop(true)
	promote_locals(f)
	expect_equal(verify_mir(MirModule(funcs: [f.clone()])).length(), 0)?
	expect_equal(block_param_count(f, 1), 1)?
	expect_true(count_op(f, MOP_LOCAL_STORE, 2) > 0)?
}

test "a parameter that is never stored is read once and has no block parameter" {
	var f = sum_loop(false)
	promote_locals(f)
	expect_equal(count_op(f, MOP_LOCAL_LOAD, 0), 1)?
}

// `fn pick(c Bool) Int`: one branch stores the local, the other does not.
fn partial_store(dead_block Bool) MirFunc {
	var f = mir_func_new("pick", true, 1, [MIR_TY_BOOL, MIR_TY_INT], MIR_TY_INT)
	sp := f.spans[0].clone()
	entry := f.new_block()
	then := f.new_block()
	other := f.new_block()
	join := f.new_block()
	c := f.emit(entry, MOP_LOCAL_LOAD, MIR_TY_BOOL, 0, 0, sp.clone())
	ex := f.push_extra(then)
	void f.push_extra(other)
	f.terminate(entry, 41, c, ex, sp.clone())

	five := f.emit(then, MOP_ICONST, MIR_TY_INT, f.add_int(5), 0, sp.clone())
	void f.emit(then, MOP_LOCAL_STORE, 0, 1, five, sp.clone())
	f.terminate(then, 40, join, 0, sp.clone())
	f.terminate(other, 40, join, 0, sp.clone())

	v := f.emit(join, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	f.terminate(join, MOP_RET, v, 0, sp.clone())

	if dead_block {
		dead := f.new_block()
		seven := f.emit(dead, MOP_ICONST, MIR_TY_INT, f.add_int(7), 0, sp.clone())
		void f.emit(dead, MOP_LOCAL_STORE, 0, 1, seven, sp.clone())
		f.terminate(dead, 40, join, 0, sp)
	}

	return f
}

test "a join where one path stores takes a parameter and zero from the other path" {
	var f = partial_store(false)
	promote_locals(f)
	expect_equal(verify_mir(MirModule(funcs: [f.clone()])).length(), 0)?
	expect_equal(block_param_count(f, 3), 1)?
	expect_equal(count_op(f, MOP_LOCAL_LOAD, 1), 0)?
}

test "a block nothing reaches still passes arguments to the join" {
	var f = partial_store(true)
	promote_locals(f)
	expect_equal(verify_mir(MirModule(funcs: [f.clone()])).length(), 0)?
	expect_equal(block_param_count(f, 3), 1)?
}

// `fn count(n Int) Int` whose first block is the loop header: the counter (l1) is read
// there before anything stores it.
fn loop_at_entry() MirFunc {
	var f = mir_func_new("count", true, 1, [MIR_TY_INT, MIR_TY_INT], MIR_TY_INT)
	sp := f.spans[0].clone()
	head := f.new_block()
	body := f.new_block()
	done := f.new_block()
	i := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	n := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, sp.clone())
	more := f.emit(head, MOP_CMP_LT, MIR_TY_BOOL, i, n, sp.clone())
	ex := f.push_extra(body)
	void f.push_extra(done)
	f.terminate(head, 41, more, ex, sp.clone())

	i2 := f.emit(body, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	one := f.emit(body, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	next := f.emit(body, MOP_ADD, MIR_TY_INT, i2, one, sp.clone())
	void f.emit(body, MOP_LOCAL_STORE, 0, 1, next, sp.clone())
	f.terminate(body, 40, head, 0, sp.clone())

	r := f.emit(done, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	f.terminate(done, MOP_RET, r, 0, sp)
	return f
}

test "a loop back to the first block gets a new entry block and is promoted" {
	var f = loop_at_entry()
	promote_locals(f)
	expect_equal(verify_mir(MirModule(funcs: [f.clone()])).length(), 0)?
	expect_equal(f.blocks.length(), 4)?
	expect_equal(block_param_count(f, 0), 0)?
	expect_equal(block_param_count(f, 3), 1)?
	expect_equal(count_op(f, MOP_LOCAL_LOAD, 1), 0)?
}

test "promoting a function that already has block parameters keeps them" {
	var f = sum_loop(false)
	promote_locals(f)

	before := block_param_count(f, 1)
	promote_locals(f)
	expect_equal(verify_mir(MirModule(funcs: [f.clone()])).length(), 0)?
	expect_equal(block_param_count(f, 1), before)?
}

// A loop that counts in l1, and writes l2 in one block and reads it in the next: l2 is
// never live at the header, so no parameter of the header carries it.
fn dead_at_header() MirFunc {
	var f = mir_func_new(
		"dead",
		true,
		1,
		[MIR_TY_INT, MIR_TY_INT, MIR_TY_INT],
		MIR_TY_INT,
	)
	sp := f.spans[0].clone()
	entry := f.new_block()
	head := f.new_block()
	write := f.new_block()
	read := f.new_block()
	done := f.new_block()
	zero := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, sp.clone())
	void f.emit(entry, MOP_LOCAL_STORE, 0, 1, zero, sp.clone())
	f.terminate(entry, 40, head, 0, sp.clone())

	i := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	n := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, sp.clone())
	more := f.emit(head, MOP_CMP_LT, MIR_TY_BOOL, i, n, sp.clone())
	ex := f.push_extra(write)
	void f.push_extra(done)
	f.terminate(head, 41, more, ex, sp.clone())

	i2 := f.emit(write, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	void f.emit(write, MOP_LOCAL_STORE, 0, 2, i2, sp.clone())
	f.terminate(write, 40, read, 0, sp.clone())

	t := f.emit(read, MOP_LOCAL_LOAD, MIR_TY_INT, 2, 0, sp.clone())
	one := f.emit(read, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	next := f.emit(read, MOP_ADD, MIR_TY_INT, t, one, sp.clone())
	void f.emit(read, MOP_LOCAL_STORE, 0, 1, next, sp.clone())
	f.terminate(read, 40, head, 0, sp.clone())

	r := f.emit(done, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, sp.clone())
	f.terminate(done, MOP_RET, r, 0, sp)
	return f
}

test "a value that only travels around a loop is not a parameter of its header" {
	var f = dead_at_header()
	promote_locals(f)
	expect_equal(verify_mir(MirModule(funcs: [f.clone()])).length(), 0)?
	expect_equal(block_param_count(f, 1), 1)?
}
