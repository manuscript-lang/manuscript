import (
	expect_equal, expect_true from "@std/test/test.ms",

	fuse_lists from "./fuse.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_INT,
	MIR_TY_LIST_BASE,
	MIR_TY_VOID,
	MOP_ADD,
	MOP_BLOCK_PARAM,
	MOP_CMP_LT,
	MOP_ICONST,
	MOP_LIST_APPEND,
	MOP_LIST_GET,
	MOP_LIST_LEN,
	MOP_LIST_NEW,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_RET,
	MirFunc,
	MirModule,
	mir_func_new from "@mir/mir.ms",
	verify_mir from "@mir/verify.ms",
)

// A function that fills a list in one loop and sums it in the next, in the form
// promotion leaves: the counters and the sum are block parameters, the lists are slots
// (l0 builds, l1 is the reader's copy). `read_twice` reads the copy again after the
// sum.
fn build_then_sum(read_twice, reuse_step Bool) MirFunc {
	var f = mir_func_new(
		"fill_then_sum",
		true,
		0,
		[MIR_TY_LIST_BASE, MIR_TY_LIST_BASE],
		MIR_TY_INT,
	)
	sp := f.spans[0].clone()
	entry := f.new_block()
	hb := f.new_block()
	fill := f.new_block()
	x := f.new_block()
	hr := f.new_block()
	take := f.new_block()
	done := f.new_block()
	new_list := f.emit(entry, MOP_LIST_NEW, MIR_TY_LIST_BASE, 0, 0, sp.clone())
	void f.emit(entry, MOP_LOCAL_STORE, MIR_TY_VOID, 0, new_list, sp.clone())

	zero := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, sp.clone())
	f.terminate(entry, 40, hb, 0, sp.clone())
	f.set_edge_args(f.blocks[entry.to_int()].term, 0, [zero])

	i := f.emit(hb, MOP_BLOCK_PARAM, MIR_TY_INT, 0, 0, sp.clone())
	ten := f.emit(hb, MOP_ICONST, MIR_TY_INT, f.add_int(10), 0, sp.clone())
	more := f.emit(hb, MOP_CMP_LT, MIR_TY_BOOL, i, ten, sp.clone())
	ex := f.push_extra(fill)
	void f.push_extra(x)
	f.terminate(hb, 41, more, ex, sp.clone())

	addr := f.emit(fill, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, sp.clone())
	void f.emit(fill, MOP_LIST_APPEND, MIR_TY_VOID, addr, i, sp.clone())

	one := f.emit(fill, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	next := f.emit(fill, MOP_ADD, MIR_TY_INT, i, one, sp.clone())
	f.terminate(fill, 40, hb, 0, sp.clone())
	f.set_edge_args(f.blocks[fill.to_int()].term, 0, [next])

	loaded := f.emit(x, MOP_LOCAL_LOAD, MIR_TY_LIST_BASE, 0, 0, sp.clone())
	void f.emit(x, MOP_LOCAL_STORE, MIR_TY_VOID, 1, loaded, sp.clone())

	len := f.emit(x, MOP_LIST_LEN, MIR_TY_INT, loaded, 0, sp.clone())
	zero2 := f.emit(x, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, sp.clone())
	f.terminate(x, 40, hr, 0, sp.clone())
	f.set_edge_args(f.blocks[x.to_int()].term, 0, [zero2, zero2])

	c := f.emit(hr, MOP_BLOCK_PARAM, MIR_TY_INT, 0, 0, sp.clone())
	sum := f.emit(hr, MOP_BLOCK_PARAM, MIR_TY_INT, 1, 0, sp.clone())
	left := f.emit(hr, MOP_CMP_LT, MIR_TY_BOOL, c, len, sp.clone())
	ex2 := f.push_extra(take)
	void f.push_extra(done)
	f.terminate(hr, 41, left, ex2, sp.clone())

	copy := f.emit(take, MOP_LOCAL_LOAD, MIR_TY_LIST_BASE, 1, 0, sp.clone())
	v := f.emit(take, MOP_LIST_GET, MIR_TY_INT, copy, c, sp.clone())
	sum2 := f.emit(take, MOP_ADD, MIR_TY_INT, sum, v, sp.clone())
	one2 := f.emit(take, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	c2 := f.emit(take, MOP_ADD, MIR_TY_INT, c, one2, sp.clone())

	// A second use of the step (`c + 1` read by the body as well) keeps it alive.
	sum3 := if reuse_step { f.emit(
		take,
		MOP_ADD,
		MIR_TY_INT,
		sum2,
		c2,
		sp.clone(),
	) } else { sum2 }
	f.terminate(take, 40, hr, 0, sp.clone())
	f.set_edge_args(f.blocks[take.to_int()].term, 0, [c2, sum3])

	if read_twice {
		// The copy is read after the loop as well: its list must stay.
		again := f.emit(done, MOP_LOCAL_LOAD, MIR_TY_LIST_BASE, 1, 0, sp.clone())
		void f.emit(done, MOP_LIST_GET, MIR_TY_INT, again, zero2, sp.clone())
	}

	f.terminate(done, MOP_RET, sum, 0, sp)
	return f
}

fn count_ops(f MirFunc, op UInt8) Int {
	var n = 0
	for blk in f.blocks {
		for id in blk.insts {
			if f.ops[id.to_int()] == op { n += 1 }
		}
	}
	return n
}

test "a list built by one loop and summed by the next becomes one loop" {
	var f = build_then_sum(false, false)
	expect_equal(
		verify_mir(
			MirModule(funcs: [f.clone()], list_elems: [MIR_TY_INT])
		).length(),
		0,
	)?
	expect_true(fuse_lists(f, []))?
	expect_equal(
		verify_mir(
			MirModule(funcs: [f.clone()], list_elems: [MIR_TY_INT])
		).length(),
		0,
	)?
	expect_equal(count_ops(f, MOP_LIST_APPEND), 0)?
	expect_equal(count_ops(f, MOP_LIST_GET), 0)?
	expect_equal(count_ops(f, MOP_LIST_LEN), 0)?
}

test "a list the reader copy reads again is not fused" {
	var f = build_then_sum(true, false)
	expect_true(not fuse_lists(f, []))?
	expect_equal(count_ops(f, MOP_LIST_APPEND), 1)?
}

test "a body that reads the step of the counter is not fused" {
	var f = build_then_sum(false, true)
	expect_true(not fuse_lists(f, []))?
	expect_equal(count_ops(f, MOP_LIST_APPEND), 1)?
}
