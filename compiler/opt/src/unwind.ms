// A test of the task's `unwinding` byte is clear when nothing that can park the task
// ran since the last test: only a park delivers a cancel, and a fault in this
// function's own code leaves the function at once instead of continuing to the test.
// Inlining leaves such tests behind, since the call they followed became part of the
// caller. This pass makes each one the constant false, and the branch folder removes it
// and its exit.
import (
	is_pure_op from "./dce.ms",
	MIR_NONE,
	MOP_ADD_CHK,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CALL,
	MOP_DIV_CHK,
	MOP_FIELD_SET,
	MOP_JMP,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_SUB_CHK,
	MOP_UNWINDING,
	MirFunc from "@mir/mir.ms",
)

// Whether running `op` can leave the byte set for the instructions after it. A call
// can, when its callee may park or fault. So can anything that is not plainly local: it
// may run a closure or wait.
fn may_set_unwinding(f MirFunc, id Int, parks List[Bool]) Bool {
	op := f.ops[id]

	if op == MOP_CALL {
		callee := f.a[id].to_int()
		return callee >= parks.length() or parks[callee]
	}

	if is_pure_op(op) or op == MOP_LOCAL_STORE or op == MOP_FIELD_SET { return false }

	return not (
		op == MOP_ADD_CHK
		or op == MOP_SUB_CHK
		or op == MOP_MUL_CHK
		or op == MOP_DIV_CHK
		or op == MOP_MOD_CHK
		or op == MOP_NEG_CHK
	)
}

// The blocks a block can go to.
export fn successors(f MirFunc, b Int) List[Int] {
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
fn set_at_end(f MirFunc, b Int, entry Bool, parks List[Bool]) Bool {
	var pending = entry

	for id in f.blocks[b].insts {
		i := id.to_int()

		if f.ops[i] == MOP_UNWINDING {
			pending = false
		} else if may_set_unwinding(f, i, parks) {
			pending = true
		}
	}

	return pending
}

// Makes each test of block `b` that is reached with the byte clear the constant false;
// whether any was.
fn clear_tests(var f MirFunc, b Int, entry Bool, parks List[Bool]) Bool {
	var pending = entry
	var changed = false

	for id in f.blocks[b].insts.clone() {
		i := id.to_int()

		if f.ops[i] == MOP_UNWINDING {
			if not pending {
				f.ops[i] = MOP_BCONST
				f.a[i] = 0
				f.b[i] = 0
				changed = true
			}

			pending = false
		} else if may_set_unwinding(f, i, parks) {
			pending = true
		}
	}

	return changed
}

// Rewrites the tests of `f` that cannot see the byte set; whether any was.
export fn prune_unwind_tests(var f MirFunc, parks List[Bool]) Bool {
	if not f.ops.contains(MOP_UNWINDING) { return false }

	n := f.blocks.length()
	var entry = [false].repeated(n)
	var work = (0..n).map(b => b)

	while not work.is_empty() {
		b := work.pop() or 0
		if not set_at_end(f, b, entry[b], parks) { continue }

		for s in successors(f, b) {
			if entry[s] { continue }

			entry[s] = true
			work.append(s)
		}
	}

	var changed = false
	for b in 0..n {
		if clear_tests(f, b, entry[b], parks) { changed = true }
	}
	return changed
}
