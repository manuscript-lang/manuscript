// Pass 2: unreachable-block pruning and backward dead-code elimination
// (preserving all side-effecting and potentially trapping instructions).
import (
	MIR_NONE,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CALL,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_ICONST,
	MOP_JMP,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_RET,
	MirFunc
) from "@mir/mir.ms"

fn is_pure_op(op UInt8) Bool {
	if op == MOP_ICONST or op == MOP_BCONST or op == MOP_LOCAL_LOAD { return true }
	if op == MOP_NOT or op == MOP_AND or op == MOP_OR { return true }

	return op >= MOP_CMP_EQ and op <= MOP_CMP_GE
}

fn mark_operands(
	f MirFunc,
	id UInt32,
	var live List[Bool],
	var work List[UInt32],
) Void {
	if id == MIR_NONE { return }

	i := id.to_int()
	op := f.ops[i]
	la := f.a[i]
	rb := f.b[i]

	if op == MOP_LOCAL_STORE {
		if rb != MIR_NONE and not live[rb.to_int()] {
			live[rb.to_int()] = true
			work.append(rb)
		}

		return
	}

	if op == MOP_CALL {
		ex := rb.to_int()
		argc := f.extra[ex].to_int()

		for k in 0..argc {
			arg := f.extra[ex + 1 + k]

			if arg != MIR_NONE and not live[arg.to_int()] {
				live[arg.to_int()] = true
				work.append(arg)
			}
		}

		return
	}

	if op == MOP_NEG_CHK or op == MOP_NOT or op == MOP_RET or op == MOP_BRIF {
		if la != MIR_NONE and not live[la.to_int()] {
			live[la.to_int()] = true
			work.append(la)
		}

		return
	}

	if (
		(op >= MOP_ADD_CHK and op <= MOP_MOD_CHK)
		or (op >= MOP_CMP_EQ and op <= MOP_CMP_GE)
		or op == MOP_AND
		or op == MOP_OR
	) {
		if la != MIR_NONE and not live[la.to_int()] {
			live[la.to_int()] = true
			work.append(la)
		}

		if rb != MIR_NONE and not live[rb.to_int()] {
			live[rb.to_int()] = true
			work.append(rb)
		}
	}
}

export fn dead_code_sweep(var f MirFunc) Void {
	if f.blocks.is_empty() { return }

	// 1. BFS reachability from entry block 0.
	var reach = f.blocks.map(b => false)
	var queue = [0]
	reach[0] = true

	var qhead = 0

	while qhead < queue.length() {
		b := queue[qhead]
		qhead += 1

		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		op := f.ops[term.to_int()]

		if op == MOP_JMP {
			t := f.a[term.to_int()].to_int()

			if not reach[t] {
				reach[t] = true
				queue.append(t)
			}
		} else if op == MOP_BRIF {
			ex := f.b[term.to_int()].to_int()
			t1 := f.extra[ex].to_int()
			t2 := f.extra[ex + 1].to_int()

			if not reach[t1] {
				reach[t1] = true
				queue.append(t1)
			}

			if not reach[t2] {
				reach[t2] = true
				queue.append(t2)
			}
		}
	}

	// 2. Seed liveness from reachable terminators and non-pure instructions.
	var live = f.ops.map(o => false)
	var work = List[UInt32]()

	for b in 0..f.blocks.length() {
		if not reach[b] {
			f.blocks[b].insts = List[UInt32]()
			continue
		}

		for id in f.blocks[b].insts {
			if not is_pure_op(f.ops[id.to_int()]) {
				live[id.to_int()] = true
				work.append(id)
			}
		}

		term := f.blocks[b].term

		if term != MIR_NONE {
			live[term.to_int()] = true
			work.append(term)
		}
	}

	// 3. Propagate liveness backward to operands.
	var whead = 0

	while whead < work.length() {
		mark_operands(f, work[whead], live, work)
		whead += 1
	}

	// 4. Filter out dead pure instructions from reachable blocks.
	for b in 0..f.blocks.length() {
		if not reach[b] { continue }

		f.blocks[b].insts = f.blocks[b].insts.filter(id => live[id.to_int()])
	}
}
