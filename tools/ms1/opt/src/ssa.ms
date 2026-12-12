// Promotes scalar locals to SSA values: a local that nothing takes the address of is
// not a memory slot but a value that changes along the control flow, so each store
// defines a value, each load reads the one that reaches it, and a join where the paths
// disagree takes it as a block parameter. Semi-pruned placement at the iterated
// dominance frontier of the stores, then the parameters nothing needs are removed.
import (
	count_inst_uses, mark_live, resolve_subst, substitute_operands from "./ops.ms",
	record_info, split_records from "./sroa.ms",
	build_cfg from "@mir/cfg.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MOP_BCONST,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_DROP,
	MOP_FCONST,
	MOP_ICONST,
	MOP_JMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MirBlock,
	MirFunc,
	MirModule,
	block_param_count,
	edge_args_of,
	is_register_ty,
	term_targets from "@mir/mir.ms",
	operands_of from "@mir/operands.ms",
	span_none from "@syntax/span.ms",
)

// The locals that can be values: a register type that nothing addresses, passes by
// reference, or drops.
fn promotable(f &MirFunc) List[Bool] {
	n := f.local_types.length()
	var ok = f.local_types.map(ty => is_register_ty(ty))
	for p in 0..f.param_is_var.length().to_int_wrapping() {
		if f.param_is_var[p] and p < n.to_int_wrapping() {
			ok[p.to_uint64_wrapping()] = false
		}
	}
	for p in 0..f.local_is_ptr.length().to_int_wrapping() {
		if f.local_is_ptr[p] and p < n.to_int_wrapping() {
			ok[p.to_uint64_wrapping()] = false
		}
	}

	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			op := f.ops[i]

			// A slot takes a value of another type as it is stored or loaded; a value
			// cannot, so such a local stays a slot.
			if op == MOP_LOCAL_LOAD and f.a[i].to_int() < n.to_int_wrapping() {
				if f.tys[i] != f.local_types[f.a[i].to_int()] {
					ok[f.a[i].to_int().to_uint64_wrapping()] = false
				}
			}
			if (
				op == MOP_LOCAL_STORE and f.a[i].to_int() < n.to_int_wrapping()
				and f.b[i] != MIR_NONE
			) {
				if f.tys[f.b[i].to_int()] != f.local_types[f.a[i].to_int()] {
					ok[f.a[i].to_int().to_uint64_wrapping()] = false
				}
			}
			if op != MOP_LOCAL_ADDR and op != MOP_DROP { continue }

			if f.a[i].to_int() < n.to_int_wrapping() {
				ok[f.a[i].to_int().to_uint64_wrapping()] = false
			}
			if (
				op == MOP_DROP and f.b[i] != MIR_NONE
				and f.b[i].to_int() < n.to_int_wrapping()
			) {
				ok[f.b[i].to_int().to_uint64_wrapping()] = false
			}
		}
	}

	return ok
}

// Where a promoted local is stored, and whether some block reads it before storing it.
type Uses {
	stores List[List[Int]]
	crosses List[Bool]
}

fn find_uses(f &MirFunc, ok &List[Bool], order &List[Int]) Uses {
	n := f.local_types.length()
	var stores = (0..n).map(_l => List[Int]())
	var crosses = [false].repeated(n)
	var stamp = [-1].repeated(n)

	for b in order {
		for id in f.blocks[b].insts {
			i := id.to_int()
			op := f.ops[i]
			if op != MOP_LOCAL_LOAD and op != MOP_LOCAL_STORE { continue }

			l := f.a[i].to_int()
			if l >= n.to_int_wrapping() or not ok[l] { continue }

			if op == MOP_LOCAL_LOAD {
				if stamp[l] != b { crosses[l.to_uint64_wrapping()] = true }
			} else if stamp[l] != b {
				stamp[l.to_uint64_wrapping()] = b
				stores[l].append(b)
			}
		}
	}

	return Uses(stores, crosses)
}

// The dominance frontier of every block.
fn frontiers(preds &List[List[Int]], idom &List[Int]) List[List[Int]] {
	var df = (0..preds.length().to_int_wrapping()).map(_b => List[Int]())

	for b in 0..preds.length().to_int_wrapping() {
		if preds[b].length() < 2 or idom[b] < 0 { continue }

		for p in preds[b] {
			var runner = p

			while runner != idom[b] {
				if not df[runner].contains(b) { df[runner].append(b) }
				runner = idom[runner]
			}
		}
	}

	return df
}

// The value a local has before anything stored it: zero of its type, made once at the
// head of the entry block.
fn zero_of(
	var f &MirFunc, var zeros &Map[UInt32, UInt32], var made &List[UInt32], ty UInt32
) UInt32 {
	known := zeros.get(ty)
	if known != null { return known }

	sp := span_none()
	var id = MIR_NONE

	if ty == MIR_TY_BOOL {
		id = f.emit(0, MOP_BCONST, ty, 0, 0, sp)
	} else if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
		id = f.emit(0, MOP_FCONST, ty, f.add_string("0"), 0, sp)
	} else {
		id = f.emit(0, MOP_ICONST, ty, f.add_int(0), 0, sp)
	}

	void f.blocks[0].insts.pop()
	zeros[ty] = id
	made.append(id)
	return id
}

// Gives the function an entry block nothing branches to: a loop back to the first block
// moves that block's body to a new block, and the entry jumps there.
fn isolate_entry(var f &MirFunc) Void {
	var looped = false
	for blk in f.blocks {
		if term_targets(f, blk.term).contains(0) { looped = true }
	}
	if not looped { return }

	moved := f.new_block()
	f.blocks[moved.to_int().to_uint64_wrapping()] = f.blocks[0].clone()
	f.blocks[0] = MirBlock([], MIR_NONE)

	for blk in f.blocks {
		if blk.term == MIR_NONE { continue }

		i := blk.term.to_int()
		if f.ops[i] == MOP_JMP and f.a[i] == 0 { f.a[i.to_uint64_wrapping()] = moved }
		if f.ops[i] != MOP_BRIF { continue }

		ex := f.b[i].to_int()
		if f.extra[ex] == 0 { f.extra[ex.to_uint64_wrapping()] = moved }
		if f.extra[ex + 1] == 0 { f.extra[(ex + 1).to_uint64_wrapping()] = moved }
	}

	f.terminate(0, MOP_JMP, moved, 0, span_none())
}

// Promotes the scalar locals of `f`.
export fn promote_locals(var f &MirFunc) Void {
	if f.blocks.is_empty() or f.is_extern { return }

	ok := promotable(f)
	if not ok.contains(true) { return }

	isolate_entry(f)

	n := f.local_types.length()
	cfg := build_cfg(f)
	uses := find_uses(f, ok, cfg.order)
	df := frontiers(cfg.preds, cfg.idom)

	// Block parameters: for each local read across blocks, the join blocks its stores
	// reach.
	var phi_locals = (0..f.blocks.length().to_int_wrapping()).map(_b => List[Int]())

	for l in 0..n {
		if not ok[l] or not uses.crosses[l] { continue }

		var work = uses.stores[l].clone()
		if l.to_int_wrapping() < f.param_count.to_int() and not work.contains(0) {
			work.append(0)
		}

		var placed = Set[Int]()
		var head = 0

		while head < work.length().to_int_wrapping() {
			for d in df[work[head]] {
				if placed.contains(d) { continue }

				placed.add(d)
				phi_locals[d].append(l.to_int_wrapping())
				if not work.contains(d) { work.append(d) }
			}

			head += 1
		}
	}

	var phi_val = (0..f.blocks.length().to_int_wrapping()).map(_b => List[UInt32]())

	for b in 0..f.blocks.length().to_int_wrapping() {
		phi_locals[b].sort()

		for k in 0..phi_locals[b].length().to_int_wrapping() {
			id := f.emit(
				b.to_uint32() or 0, MOP_BLOCK_PARAM, f.local_types[phi_locals[b][k]],
				(block_param_count(f, b.to_uint32() or 0) + k).to_uint32() or 0, 0,
				span_none()
			)
			phi_val[b].append(id)
			void f.blocks[b].insts.pop()
		}
	}

	rename(f, ok, cfg.idom, cfg.order, phi_locals, phi_val)
	prune_params(f)
}

// One walk down the dominator tree, with the value each local has at that point.
fn rename(
	var f &MirFunc, ok &List[Bool], idom, order &List[Int], phi_locals &List[List[Int]],
	phi_val &List[List[UInt32]]
) Void {
	n := f.local_types.length()
	nb := f.blocks.length()
	var cur = [MIR_NONE].repeated(n)
	var subst = f.ops.map(_o => MIR_NONE)
	var zeros = Map[UInt32, UInt32]()
	var made = List[UInt32]()
	var entry_loads = List[UInt32]()
	var kids = (0..nb).map(_b => List[Int]())
	for b in order {
		if b != 0 { kids[idom[b]].append(b) }
	}

	// A parameter starts as itself: its slot holds the argument on entry.
	for l in 0..f.param_count.to_int() {
		if l >= n.to_int_wrapping() or not ok[l] { continue }

		id := f.emit(
			0, MOP_LOCAL_LOAD, f.local_types[l], l.to_uint32() or 0, 0, span_none()
		)
		void f.blocks[0].insts.pop()
		entry_loads.append(id)
		cur[l.to_uint64_wrapping()] = id
	}

	var kept = (0..nb).map(_b => List[UInt32]())
	var undo_l = List[Int]()
	var undo_v = List[UInt32]()

	// Frames: the block, and the length of the undo log when it was entered, or -1.
	var stack = [[0, -1]]

	while not stack.is_empty() {
		frame := stack.pop() or [0, 0]
		b := frame[0]

		if frame[1] >= 0 {
			while undo_l.length().to_int_wrapping() > frame[1] {
				cur[(undo_l.pop() or 0).to_uint64_wrapping()] = undo_v.pop() or MIR_NONE
			}
			continue
		}

		stack.append([b, undo_l.length().to_int_wrapping()])

		for k in 0..phi_locals[b].length().to_int_wrapping() {
			l := phi_locals[b][k]
			undo_l.append(l)
			undo_v.append(cur[l])
			cur[l.to_uint64_wrapping()] = phi_val[b][k]
		}

		for id in f.blocks[b].insts.clone() {
			i := id.to_int()
			op := f.ops[i]
			is_local := (
				(op == MOP_LOCAL_LOAD or op == MOP_LOCAL_STORE)
				and f.a[i].to_int() < n.to_int_wrapping()
			)

			if not is_local or not ok[f.a[i].to_int()] {
				kept[b].append(id)
				continue
			}

			l := f.a[i].to_int()

			if op == MOP_LOCAL_LOAD {
				value := if cur[l] != MIR_NONE {
					cur[l]
				} else {
					zero_of(f, zeros, made, f.local_types[l])
				}
				subst[i.to_uint64_wrapping()] = value
				continue
			}

			undo_l.append(l)
			undo_v.append(cur[l])
			cur[l.to_uint64_wrapping()] = resolve_subst(subst, f.b[i])
		}

		term := f.blocks[b].term
		targets := term_targets(f, term)

		for e in 0..targets.length().to_int_wrapping() {
			t := targets[e].to_int()
			if phi_locals[t].is_empty() { continue }

			var args = edge_args_of(f, term, e)
			args.extend(
				phi_locals[t].map(
					l => if cur[l] != MIR_NONE {
						cur[l]
					} else {
						zero_of(f, zeros, made, f.local_types[l])
					}
				)
			)
			f.set_edge_args(term, e, args)
		}

		for c in kids[b] { stack.append([c, -1]) }
	}

	// A block nothing reaches still jumps into blocks that take parameters: it passes
	// zeros.
	for b in 0..nb {
		term := f.blocks[b].term
		if idom[b] >= 0 or term == MIR_NONE { continue }

		targets := term_targets(f, term)

		for e in 0..targets.length().to_int_wrapping() {
			t := targets[e].to_int()
			if phi_locals[t].is_empty() { continue }

			var args = edge_args_of(f, term, e)
			args.extend(
				phi_locals[t].map(
					l => zero_of(f, zeros, made, f.local_types[l])
				)
			)
			f.set_edge_args(term, e, args)
		}
	}

	for b in 0..nb {
		if idom[b] < 0 { continue }

		// Existing parameters stay first, then the new ones, then the rest.
		var head = kept[b].filter(id => f.ops[id.to_int()] == MOP_BLOCK_PARAM)
		head.extend(phi_val[b])

		if b == 0 {
			head.extend(made)
			head.extend(entry_loads)
		}

		head.extend(kept[b].filter(id => f.ops[id.to_int()] != MOP_BLOCK_PARAM))
		f.blocks[b].insts = head
	}

	substitute_operands(f, subst)
}

// Removes the block parameters nothing reads, and those every edge fills with one
// value (or with the parameter itself), until none is left.
fn prune_params(var f &MirFunc) Void {
	var changed = true

	while changed {
		changed = prune_pass(f)
		if remove_dead_params(f) { changed = true }
	}
}

// Removes the block parameters no instruction reads, directly or through the parameters
// it feeds: a value that only travels around a loop is dead, whatever number of
// parameters it passes through.
fn remove_dead_params(var f &MirFunc) Bool {
	nb := f.blocks.length()
	var live = [false].repeated(f.ops.length())
	var work = List[UInt32]()
	var home = [-1].repeated(f.ops.length())
	for b in 0..nb {
		for id in f.blocks[b].insts {
			if f.ops[id.to_int()] == MOP_BLOCK_PARAM {
				home[id.to_int().to_uint64_wrapping()] = b.to_int_wrapping()
			}
		}
	}

	// Every operand that is not an edge argument is a real use.
	for b in 0..nb {
		for id in f.blocks[b].insts {
			if f.ops[id.to_int()] == MOP_BLOCK_PARAM { continue }

			for v in operands_of(f, id) { mark_live(v, live, work) }
		}

		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		skip := edge_args_of(f, term, 0).length() + edge_args_of(f, term, 1).length()
		ops := operands_of(f, term)
		for k in skip..ops.length() { mark_live(ops[k], live, work) }
	}

	// A live parameter makes live the argument every edge passes for it.
	var incoming = (0..nb).map(_b => List[List[Int]]())

	for b in 0..nb {
		term := f.blocks[b].term
		targets := term_targets(f, term)
		for e in 0..targets.length().to_int_wrapping() {
			incoming[targets[e].to_int()].append([term.to_int(), e])
		}
	}

	while not work.is_empty() {
		id := work.pop() or MIR_NONE
		if f.ops[id.to_int()] != MOP_BLOCK_PARAM { continue }

		k := f.a[id.to_int()].to_int()
		blk := home[id.to_int()]

		for edge in incoming[blk] {
			args := edge_args_of(f, edge[0].to_uint32() or 0, edge[1])
			if k < args.length().to_int_wrapping() { mark_live(args[k], live, work) }
		}
	}

	var changed = false

	for b in 1..nb {
		var k = block_param_count(f, b.to_uint32() or 0) - 1

		while k >= 0 {
			if not live[f.blocks[b].insts[k].to_int()] {
				remove_param(f, b.to_int_wrapping(), k, incoming[b])
				changed = true
			}

			k -= 1
		}
	}

	return changed
}

fn prune_pass(var f &MirFunc) Bool {
	nb := f.blocks.length()
	var uses = [0].repeated(f.ops.length())

	// The edges into each block, as terminator id and edge.
	var incoming = (0..nb).map(_b => List[List[Int]]())

	for b in 0..nb {
		for id in f.blocks[b].insts { count_inst_uses(f, id, uses) }

		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		count_inst_uses(f, term, uses)

		targets := term_targets(f, term)
		for e in 0..targets.length().to_int_wrapping() {
			incoming[targets[e].to_int()].append([term.to_int(), e])
		}
	}

	var subst = f.ops.map(_o => MIR_NONE)
	var changed = false

	for b in 1..nb {
		if incoming[b].is_empty() { continue }

		var k = block_param_count(f, b.to_uint32() or 0) - 1

		while k >= 0 {
			pid := f.blocks[b].insts[k]
			args := incoming[b].map(
				edge => edge_args_of(
					f, edge[0].to_uint32() or 0, edge[1]
				)[k]
			)
			own := args.filter(v => v == pid).length()
			others := args.filter(v => v != pid).map(v => resolve_subst(subst, v))
			first := if others.is_empty() { MIR_NONE } else { others[0] }
			same := others.all(v => v == first)

			if uses[pid.to_int()] - own.to_int_wrapping() == 0 {
				changed = true
			} else if (
				same and others.length() == args.length() - own
				and not others.is_empty()
			) {
				subst[pid.to_int().to_uint64_wrapping()] = first
				uses[first.to_int().to_uint64_wrapping()] = (
					uses[first.to_int()] + uses[pid.to_int()] - own.to_int_wrapping()
				)
				changed = true
			} else {
				k -= 1
				continue
			}

			for v in others {
				uses[v.to_int().to_uint64_wrapping()] = uses[v.to_int()] - 1
			}
			remove_param(f, b.to_int_wrapping(), k, incoming[b])
			k -= 1
		}
	}

	if changed { substitute_operands(f, subst) }
	return changed
}

// Takes parameter `k` out of block `b` and the argument for it out of every edge into
// the block.
fn remove_param(var f &MirFunc, b, k Int, edges &List[List[Int]]) Void {
	for edge in edges {
		term := edge[0].to_uint32() or 0
		args := edge_args_of(f, term, edge[1])
		f.set_edge_args(
			term, edge[1],
			(0..args.length().to_int_wrapping()).filter(j => j != k).map(j => args[j])
		)
	}

	insts := f.blocks[b].insts.clone()
	f.blocks[b].insts = (0..insts.length().to_int_wrapping()).filter(j => j != k).map(
		j => insts[j]
	)
	f.ops[insts[k].to_int().to_uint64_wrapping()] = 0
	for j in k..block_param_count(f, b.to_uint32() or 0) {
		f.a[f.blocks[b].insts[j].to_int().to_uint64_wrapping()] = j.to_uint32() or 0
	}
}

// Splits the record locals of every function into field locals, then promotes the
// scalar locals.
export fn promote_module_locals(var mir &MirModule) Void {
	info := record_info(mir)

	for idx in 0..mir.funcs.length().to_int_wrapping() {
		split_records(mir.funcs[idx], info)
		promote_locals(mir.funcs[idx])
	}
}
