// A test of the task's `unwinding` byte is clear when nothing that can park the task
// ran since the last test: only a park delivers a cancel, and a fault in this
// function's own code leaves the function at once instead of continuing to the test.
// Inlining leaves such tests behind, since the call they followed became part of the
// caller. This pass makes each one the constant false, and the branch folder removes it
// and its exit.
import (
	MIR_NONE,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CALL,
	MOP_DROP,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_JMP,
	MOP_LIST_GET,
	MOP_LIST_INSERT,
	MOP_LIST_REMOVE,
	MOP_LIST_SET,
	MOP_LIST_SORT,
	MOP_LIST_SORT_CMP,
	MOP_LIST_SPLICE,
	MOP_MAP_UPDATE,
	MOP_PROMISE_WAIT,
	MOP_TASK_GROW,
	MOP_UNWINDING,
	MirFunc,
	MirModule from "@mir/mir.ms",
	drop_runs_user_code from "@mir/needs_drop.ms",
)

// What the tests need to know about the module: which functions can park or fault, and
// the types whose drop only frees memory.
export type Unwind {
	parks List[Bool]
	quiet Set[UInt32]
}

// The facts of `module`; the quiet types are those of its `DROP`s.
export fn unwind_facts(module &MirModule) Unwind {
	var quiet = Set[UInt32]()
	var seen = Set[UInt32]()

	for f in module.funcs {
		for blk in f.blocks {
			for id in blk.insts {
				i := id.to_int()
				if f.ops[i] != MOP_DROP or seen.contains(f.tys[i]) { continue }

				seen.add(f.tys[i])
				if not drop_runs_user_code(module, f.tys[i]) {
					quiet.add(f.tys[i])
				}
			}
		}
	}

	return Unwind(module.parks.clone(), quiet)
}

// Whether position `k` of `insts` holds an `unwinding` test.
fn is_test_at(f &MirFunc, insts &List[UInt32], k Int) Bool {
	return (
		k < insts.length().to_int_wrapping()
		and f.ops[insts[k].to_int()] == MOP_UNWINDING
	)
}

// Whether running instruction `id` can leave the byte set for the instructions after
// it: a call whose callee may park/fault, an indirect or interface call, an operation
// that runs a callback or drops a value through its glue, a bounds-checked list access
// or mutator that posts a fault and falls through to `after_call`, or a wait.
fn may_set_unwinding(
	f &MirFunc, id Int, uw &Unwind, safe &List[Bool], tested Bool
) Bool {
	parks := uw.parks
	op := f.ops[id]

	// A read the range analysis proved in range posts no fault. One with no test right
	// after it is emitted to leave the function at once, so it never leaves the byte
	// set.
	if (
		op == MOP_LIST_GET
		and (not tested or (id < safe.length().to_int_wrapping() and safe[id]))
	) {
		return false
	}
	if op == MOP_DROP and uw.quiet.contains(f.tys[id]) { return false }

	if op == MOP_CALL {
		callee := f.a[id].to_int()
		return callee >= parks.length().to_int_wrapping() or parks[callee]
	}

	return (
		op == MOP_INDIRECT_CALL or op == MOP_IFACE_CALL or op == MOP_PROMISE_WAIT
		or op == MOP_LIST_GET or op == MOP_LIST_SET or op == MOP_LIST_INSERT
		or op == MOP_LIST_REMOVE or op == MOP_LIST_SORT or op == MOP_LIST_SORT_CMP
		or op == MOP_LIST_SPLICE or op == MOP_MAP_UPDATE or op == MOP_DROP
		or op == MOP_TASK_GROW
	)
}

// The blocks a block can go to.
export fn successors(f &MirFunc, b Int) List[Int] {
	term := f.blocks[b].term
	if term == MIR_NONE { return [] }

	ti := term.to_int()
	if f.ops[ti] == MOP_JMP { return [f.a[ti].to_int()] }
	if f.ops[ti] != MOP_BRIF { return [] }

	ex := f.b[ti].to_int()
	return [f.extra[ex].to_int(), f.extra[ex + 1].to_int()]
}

// Whether the byte may be set at the end of block `b`, given whether it may be at its
// start.
fn set_at_end(f &MirFunc, b Int, entry Bool, uw &Unwind, safe &List[Bool]) Bool {
	var pending = entry
	insts := f.blocks[b].insts

	for k in 0..insts.length().to_int_wrapping() {
		i := insts[k].to_int()

		if f.ops[i] == MOP_UNWINDING {
			pending = false
		} else if may_set_unwinding(f, i, uw, safe, is_test_at(f, insts, (k + 1))) {
			pending = true
		}
	}

	return pending
}

// Makes each test of block `b` that is reached with the byte clear the constant false;
// whether any was.
fn clear_tests(var f &MirFunc, b Int, entry Bool, uw &Unwind, safe &List[Bool]) Bool {
	var pending = entry
	var changed = false
	insts := f.blocks[b].insts.clone()

	for k in 0..insts.length().to_int_wrapping() {
		i := insts[k].to_int()

		if f.ops[i] == MOP_UNWINDING {
			if not pending {
				f.ops[i.to_uint64_wrapping()] = MOP_BCONST
				f.a[i.to_uint64_wrapping()] = 0
				f.b[i.to_uint64_wrapping()] = 0
				changed = true
			}

			pending = false
		} else if may_set_unwinding(f, i, uw, safe, is_test_at(f, insts, (k + 1))) {
			pending = true
		}
	}

	return changed
}

// Rewrites the tests of `f` that cannot see the byte set; whether any was.
export fn prune_unwind_tests(var f &MirFunc, uw &Unwind) Bool {
	return prune_unwind_tests_with(f, uw, [])
}

// The same, where the reads `safe` marks (by instruction id) are known not to fault.
export fn prune_unwind_tests_with(var f &MirFunc, uw &Unwind, safe &List[Bool]) Bool {
	if not f.ops.contains(MOP_UNWINDING) { return false }

	n := f.blocks.length()
	var entry = [false].repeated(n)
	var work = (0..n).map(b => b)

	while not work.is_empty() {
		b := work.pop() or 0
		if not set_at_end(f, b.to_int_wrapping(), entry[b], uw, safe) { continue }

		for s in successors(f, b.to_int_wrapping()) {
			if entry[s] { continue }

			entry[s.to_uint64_wrapping()] = true
			work.append(s.to_uint64_wrapping())
		}
	}

	var changed = false
	for b in 0..n {
		if clear_tests(f, b.to_int_wrapping(), entry[b], uw, safe) { changed = true }
	}
	return changed
}
