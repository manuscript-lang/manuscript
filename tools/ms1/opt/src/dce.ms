// Pass 2: CFG cleanup (same-target BRIF collapse, trampoline jump threading,
// single-predecessor block merging), unreachable-block pruning, and backward
// dead-code elimination (preserving all side-effecting and trapping ops).
import (
	Queue from "@std/collections/queue.ms",

	mark_inst_operands, mark_live, substitute_operands from "./ops.ms",
	MIR_NONE,
	MOP_ADD,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_BYTES_DECODE_UTF8,
	MOP_BYTES_INDEX_OF_BYTE,
	MOP_CAST,
	MOP_CLOSURE,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_FCONST,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FLOAT_TO_STR,
	MOP_ICONST,
	MOP_IFACE_BOX,
	MOP_INT_TO_U32,
	MOP_JMP,
	MOP_LIST_CLONE,
	MOP_LIST_CONST_VIEW,
	MOP_LIST_JOIN,
	MOP_LIST_LEN,
	MOP_LIST_NEW,
	MOP_LIST_NEW_CAP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_MAP_CLONE,
	MOP_MAP_CONTAINS,
	MOP_MAP_GET,
	MOP_MAP_KEYS,
	MOP_MAP_LEN,
	MOP_MAP_NEW,
	MOP_MAP_VALUES,
	MOP_MUL,
	MOP_NOT,
	MOP_NULL,
	MOP_OR,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_INDEX_OF,
	MOP_STR_JOIN,
	MOP_STR_LAST_INDEX_OF,
	MOP_STR_LINES,
	MOP_STR_LOWER,
	MOP_STR_PARSE_INT,
	MOP_STR_REPLACE,
	MOP_STR_SCALAR_LEN,
	MOP_STR_SCALAR_TEXT,
	MOP_STR_SPLIT,
	MOP_STR_SPLIT_AT,
	MOP_STR_SPLIT_FRAME,
	MOP_STR_TRIM,
	MOP_STR_VIEW_BYTES,
	MOP_SUB,
	MOP_VALUE_COPY,
	MirFunc,
	block_param_count,
	edge_args_of,
	is_scalar_binop,
	is_scalar_unop,
	kill_inst from "@mir/mir.ms",
)

export fn is_pure_op(op UInt8) Bool {
	if is_scalar_binop(op) or is_scalar_unop(op) or op == MOP_LIST_CONST_VIEW {
		return true
	}
	if (
		op == MOP_ICONST or op == MOP_ADD or op == MOP_SUB or op == MOP_MUL
		or op == MOP_BCONST or op == MOP_SCONST or op == MOP_LOCAL_LOAD
		or op == MOP_LOCAL_ADDR or op == MOP_FIELD_ADDR or op == MOP_STRUCT_INIT
		or op == MOP_STR_JOIN or op == MOP_FIELD_GET or op == MOP_CAST
		or (op >= MOP_NULL and op <= MOP_RES_UNWRAP_OK)
		or (op >= MOP_RES_UNWRAP_ERR and op <= MOP_LIST_NEW) or op == MOP_LIST_LEN
		or op == MOP_LIST_NEW_CAP or op == MOP_STR_VIEW_BYTES or op == MOP_LIST_JOIN
		or op == MOP_LIST_CLONE or op == MOP_VALUE_COPY or op == MOP_MAP_NEW
		or op == MOP_MAP_GET or op == MOP_MAP_CONTAINS or op == MOP_MAP_LEN
		or op == MOP_MAP_CLONE or op == MOP_MAP_KEYS or op == MOP_MAP_VALUES
		or op == MOP_STR_SPLIT or op == MOP_STR_SPLIT_AT or op == MOP_STR_SPLIT_FRAME
		or op == MOP_STR_REPLACE or op == MOP_STR_TRIM or op == MOP_INT_TO_U32
		or op == MOP_BYTES_DECODE_UTF8 or op == MOP_BYTES_INDEX_OF_BYTE
		or op == MOP_STR_PARSE_INT or op == MOP_STR_SCALAR_TEXT or op == MOP_STR_LINES
		or op == MOP_STR_LAST_INDEX_OF or op == MOP_STR_SCALAR_LEN
		or op == MOP_STR_INDEX_OF or op == MOP_STR_LOWER or op == MOP_IFACE_BOX
		or op == MOP_FCONST or op == MOP_FLOAT_TO_STR or op == MOP_CLOSURE
	) {
		return true
	}
	if op == MOP_NOT or op == MOP_AND or op == MOP_OR { return true }

	return op >= MOP_CMP_EQ and op <= MOP_CMP_GE
}

// Where an edge ends up and what it passes there.
type Threaded {
	target UInt32
	args List[UInt32]
}

// Follows blocks that only jump on. Such a block has no parameters, so what its jump
// passes does not depend on it and replaces what the first edge passed (nothing).
fn resolve_trampoline(f &MirFunc, target UInt32, args &List[UInt32]) Threaded {
	var cur = target
	var cur_args = args.clone()
	var steps = 0
	limit := f.blocks.length()

	while steps < limit.to_int_wrapping() {
		blk := f.blocks[cur.to_int()]
		if not blk.insts.is_empty() or blk.term == MIR_NONE { break }
		if f.ops[blk.term.to_int()] != MOP_JMP { break }

		next := f.a[blk.term.to_int()]
		if next == cur { break }

		cur = next
		cur_args = edge_args_of(f, blk.term, 0)
		steps += 1
	}

	return Threaded(cur, cur_args)
}

fn simplify_branches_and_thread(var f &MirFunc) Void {
	for b in 0..f.blocks.length().to_int_wrapping() {
		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		ti := term.to_int()
		op := f.ops[ti]

		if op == MOP_JMP {
			t := resolve_trampoline(f, f.a[ti], edge_args_of(f, term, 0))
			f.a[ti.to_uint64_wrapping()] = t.target
			f.set_edge_args(term, 0, t.args)
			continue
		}

		if op == MOP_BRIF {
			ex := f.b[ti].to_int()
			first := f.extra[ex]
			second := f.extra[ex + 1]
			var t1 = resolve_trampoline(f, first, edge_args_of(f, term, 0))
			var t2 = resolve_trampoline(f, second, edge_args_of(f, term, 1))

			// A branch cannot reach one block twice with different arguments: the
			// edge that threading changed keeps the block it had.
			if t1.target == t2.target and t1.args != t2.args {
				if t1.target != first {
					t1 = Threaded(first, edge_args_of(f, term, 0))
				} else {
					t2 = Threaded(second, edge_args_of(f, term, 1))
				}
			}

			f.extra[ex.to_uint64_wrapping()] = t1.target
			f.extra[(ex + 1).to_uint64_wrapping()] = t2.target
			f.set_edge_args(term, 0, t1.args.clone())
			f.set_edge_args(term, 1, t2.args.clone())

			if t1.target == t2.target and t1.args == t2.args {
				f.ops[ti.to_uint64_wrapping()] = MOP_JMP
				f.a[ti.to_uint64_wrapping()] = t1.target
				f.b[ti.to_uint64_wrapping()] = 0
				f.set_edge_args(term, 1, [])
			}
		}
	}
}

fn compute_reachable(f &MirFunc) List[Bool] {
	n := f.blocks.length()
	var reach = f.blocks.map(b => false)
	if n == 0 { return reach }

	var queue = Queue[Int]()
	void queue.enqueue(0)
	reach[0] = true

	while true {
		next := queue.dequeue()
		if next == null { break }

		b := next
		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		ti := term.to_int()
		op := f.ops[ti]

		if op == MOP_JMP {
			t := f.a[ti].to_int()

			if not reach[t] {
				reach[t.to_uint64_wrapping()] = true
				void queue.enqueue(t)
			}
		} else if op == MOP_BRIF {
			ex := f.b[ti].to_int()
			t1 := f.extra[ex].to_int()
			t2 := f.extra[ex + 1].to_int()

			if not reach[t1] {
				reach[t1.to_uint64_wrapping()] = true
				void queue.enqueue(t1)
			}

			if not reach[t2] {
				reach[t2.to_uint64_wrapping()] = true
				void queue.enqueue(t2)
			}
		}
	}

	return reach
}

fn merge_single_pred_blocks(var f &MirFunc) Bool {
	n := f.blocks.length()
	if n <= 1 { return false }

	var merged = false
	var reach = compute_reachable(f)
	var pred_count = f.blocks.map(b => 0)

	for b in 0..n {
		if not reach[b] { continue }

		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		ti := term.to_int()
		op := f.ops[ti]

		if op == MOP_JMP {
			t := f.a[ti].to_int()
			t_at := t.to_uint64_wrapping()
			pred_count[t_at] += 1
		} else if op == MOP_BRIF {
			ex := f.b[ti].to_int()
			t1 := f.extra[ex].to_int()
			t2 := f.extra[ex + 1].to_int()
			t1_at := t1.to_uint64_wrapping()
			pred_count[t1_at] += 1

			t2_at := t2.to_uint64_wrapping()
			pred_count[t2_at] += 1
		}
	}

	for a in 0..n {
		if not reach[a] { continue }

		while true {
			term := f.blocks[a].term
			if term == MIR_NONE { break }

			ti := term.to_int()
			if f.ops[ti] != MOP_JMP { break }

			b := f.a[ti].to_int()
			if b == 0 or b == a.to_int_wrapping() or not reach[b] or pred_count[b] != 1 {
				break
			}

			// The one edge into `b` gives its parameters their values.
			var b_insts = f.blocks[b].insts.clone()
			args := edge_args_of(f, term, 0)
			nparams := block_param_count(f, b.to_uint32() or 0)

			if nparams > 0 {
				var subst = f.ops.map(_o => MIR_NONE)
				for k in 0..nparams {
					subst[b_insts[k].to_int().to_uint64_wrapping()] = args[k]
				}
				b_insts = (nparams..b_insts.length().to_int_wrapping()).map(
					k => b_insts[k]
				)
				substitute_operands(f, subst)
			}

			f.set_edge_args(term, 0, [])
			f.blocks[a].insts.extend(b_insts)
			f.blocks[a].term = f.blocks[b].term
			f.blocks[b].insts = List[UInt32]()
			f.blocks[b].term = MIR_NONE
			f.terminate(
				b.to_uint32() or 0, MOP_RET, MIR_NONE, MIR_NONE, f.spans[ti].clone()
			)
			reach[b.to_uint64_wrapping()] = false
			pred_count[b.to_uint64_wrapping()] = 0
			merged = true
		}
	}

	return merged
}

export fn dead_code_sweep(var f &MirFunc) Bool {
	if f.blocks.is_empty() { return false }

	simplify_branches_and_thread(f)

	merged := merge_single_pred_blocks(f)
	simplify_branches_and_thread(f)

	reach := compute_reachable(f)
	var dummy_terms = List[UInt32]()

	for b in 0..f.blocks.length().to_int_wrapping() {
		if reach[b] { continue }

		f.blocks[b].insts = List[UInt32]()

		old_term := f.blocks[b].term

		if old_term != MIR_NONE {
			if (
				f.ops[old_term.to_int()] == MOP_RET
				and f.a[old_term.to_int()] == MIR_NONE
			) {
				dummy_terms.append(old_term)
			} else {
				old_span := f.spans[old_term.to_int()].clone()
				f.blocks[b].term = MIR_NONE
				f.terminate(b.to_uint32() or 0, MOP_RET, MIR_NONE, MIR_NONE, old_span)
				dummy_terms.append(f.blocks[b].term)
			}
		}
	}

	var live = f.ops.map(o => false)
	var work = List[UInt32]()
	for dt in dummy_terms {
		if dt != MIR_NONE { live[dt.to_int().to_uint64_wrapping()] = true }
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		if not reach[b] { continue }

		for id in f.blocks[b].insts {
			if not is_pure_op(f.ops[id.to_int()]) {
				mark_live(id, live, work)
			}
		}
		mark_live(f.blocks[b].term, live, work)
	}

	var whead = 0

	while whead < work.length().to_int_wrapping() {
		mark_inst_operands(f, work[whead], live, work)
		whead += 1
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		if not reach[b] { continue }

		f.blocks[b].insts = f.blocks[b].insts.filter(id => live[id.to_int()])
	}

	// Zero eliminated instruction opcodes so backend scans over f.ops
	// (e.g. MOP_IFACE_BOX vtable discovery) never see ghost instructions.
	for i in 1..f.ops.length().to_int_wrapping() {
		if not live[i] { kill_inst(f, i) }
	}
	return merged
}
