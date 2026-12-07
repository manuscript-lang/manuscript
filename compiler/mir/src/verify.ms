// Structural and CFG verifier for packed SoA MIR.
import (
	MIR_NONE,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_CALL,
	MOP_JMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_RET,
	MirFunc,
	MirModule,
	block_param_count,
	edge_args_of,
	is_register_ty,
	term_targets from "./mir.ms",
	operands_of from "./operands.ms",
)

export fn verify_mir(module MirModule) List[String] {
	var errors = List[String]()
	fn_count := module.funcs.length()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		blk_count := f.blocks.length()
		for k in 0..f.scopes.length() {
			if f.scopes[k].parent.to_int() > k {
				errors.append(
					f"{f.name}: scope {k + 1} has parent {f.scopes[k].parent} that is not before it"
				)
			}
		}
		for k in 0..f.inst_scopes.length() {
			if f.inst_scopes[k].to_int() > f.scopes.length() {
				errors.append(
					f"{f.name}: inst {k} has scope {f.inst_scopes[k]} out of range"
				)
			}
		}

		loc_count := f.local_types.length()

		for b_idx in 0..blk_count {
			blk := f.blocks[b_idx]

			for inst in blk.insts {
				op := f.ops[inst.to_int()]
				if op == MOP_CALL and f.a[inst.to_int()].to_int() >= fn_count {
					errors.append(f"{f.name}: bb{b_idx} calls out-of-range function id")
				}
				if (
					(
						op == MOP_LOCAL_LOAD
						or op == MOP_LOCAL_STORE
						or op == MOP_LOCAL_ADDR
					)
					and f.a[inst.to_int()].to_int() >= loc_count
				) {
					errors.append(
						f"{f.name}: bb{b_idx} inst {inst} op {op} local {f.a[inst.to_int()]} >= {loc_count}"
					)
				}
			}

			if blk.term == MIR_NONE {
				errors.append(f"{f.name}: bb{b_idx} has no terminator")
				continue
			}

			top := f.ops[blk.term.to_int()]

			if top == MOP_JMP {
				if f.a[blk.term.to_int()].to_int() >= blk_count {
					errors.append(f"{f.name}: bb{b_idx} jmp target out of range")
				}
			} else if top == MOP_BRIF {
				ex := f.b[blk.term.to_int()].to_int()
				if (
					f.extra[ex].to_int() >= blk_count
					or f.extra[ex + 1].to_int() >= blk_count
				) {
					errors.append(f"{f.name}: bb{b_idx} brif target out of range")
				}
			} else if top != MOP_RET {
				errors.append(f"{f.name}: bb{b_idx} invalid terminator op {top}")
			}
		}

		if errors.is_empty() { verify_ssa(f, errors) }
	}

	return errors
}

// The immediate dominator of each block reachable from block 0 (Cooper, Harvey and
// Kennedy), -1 for an unreachable block; block 0 is its own.
fn dominators(f MirFunc) List[Int] {
	n := f.blocks.length()
	var idom = [-1].repeated(n)
	var order = List[Int]()
	var rank = [-1].repeated(n)
	var state = [0].repeated(n)
	var stack = [0]
	state[0] = 1

	// Reverse post-order by depth-first search.
	var post = List[Int]()
	var next_succ = [0].repeated(n)

	while not stack.is_empty() {
		b := stack[stack.length() - 1]
		succ := term_targets(f, f.blocks[b].term)

		if next_succ[b] < succ.length() {
			t := succ[next_succ[b]].to_int()
			next_succ[b] += 1

			if t < n and state[t] == 0 {
				state[t] = 1
				stack.append(t)
			}
		} else {
			post.append(b)
			void stack.pop()
		}
	}

	for k in 0..post.length() {
		b := post[post.length() - 1 - k]
		rank[b] = k
		order.append(b)
	}

	var preds = (0..n).map(_i => List[Int]())
	for b in order {
		for t in term_targets(f, f.blocks[b].term) {
			if t.to_int() < n { preds[t.to_int()].append(b) }
		}
	}
	idom[0] = 0

	var changed = true

	while changed {
		changed = false

		for b in order {
			if b == 0 { continue }

			var new_idom = -1

			for p in preds[b] {
				if idom[p] < 0 { continue }

				if new_idom < 0 {
					new_idom = p
					continue
				}

				var x = p
				var y = new_idom

				while x != y {
					while rank[x] > rank[y] { x = idom[x] }
					while rank[y] > rank[x] { y = idom[y] }
				}

				new_idom = x
			}

			if new_idom != idom[b] {
				idom[b] = new_idom
				changed = true
			}
		}
	}

	return idom
}

fn dominates(idom List[Int], a, b Int) Bool {
	var cur = b

	while cur != a {
		if cur <= 0 or idom[cur] < 0 { return false }

		cur = idom[cur]
	}

	return true
}

// Block parameters come first, each edge passes what its target takes, and every value
// is defined where it dominates its uses.
fn verify_ssa(f MirFunc, var errors List[String]) Void {
	n := f.blocks.length()
	idom := dominators(f)
	var def_blk = [-1].repeated(f.ops.length())
	var def_pos = [0].repeated(f.ops.length())
	if block_param_count(f, 0) > 0 {
		errors.append(f"{f.name}: the entry block has parameters")
	}

	for b in 0..n {
		var in_params = true

		for k in 0..f.blocks[b].insts.length() {
			id := f.blocks[b].insts[k].to_int()
			def_blk[id] = b
			def_pos[id] = k

			if f.ops[id] != MOP_BLOCK_PARAM {
				in_params = false
			} else if not in_params {
				errors.append(
					f"{f.name}: bb{b} has a block parameter after an instruction"
				)
			}
		}
	}

	for b in 0..n {
		if idom[b] < 0 { continue }

		blk := f.blocks[b]

		for k in 0..blk.insts.length() {
			id := blk.insts[k]
			for v in operands_of(f, id) {
				check_def(f, idom, def_blk, def_pos, b, k, id, v, errors)
			}
		}

		if blk.term == MIR_NONE { continue }

		for v in operands_of(f, blk.term) {
			check_def(
				f,
				idom,
				def_blk,
				def_pos,
				b,
				blk.insts.length(),
				blk.term,
				v,
				errors,
			)
		}

		targets := term_targets(f, blk.term)
		if targets.length() == 2 and targets[0] == targets[1] {
			if edge_args_of(f, blk.term, 0) != edge_args_of(f, blk.term, 1) {
				errors.append(
					f"{f.name}: bb{b} branches twice to bb{targets[0]} with different arguments"
				)
			}
		}
		if targets.contains(0) {
			errors.append(f"{f.name}: bb{b} jumps to the entry block")
		}

		for e in 0..2 {
			args := edge_args_of(f, blk.term, e)
			want := if e < targets.length() { block_param_count(f, targets[e]) } else { 0 }

			if args.length() != want {
				errors.append(
					f"{f.name}: bb{b} edge {e} passes {args.length()} values to {want} parameters"
				)
				continue
			}

			for k in 0..want {
				pid := f.blocks[targets[e].to_int()].insts[k].to_int()

				if not is_register_ty(f.tys[pid]) {
					errors.append(
						f"{f.name}: bb{b} parameter {k} is not a register type"
					)
				} else if args[k] == MIR_NONE or f.tys[args[k].to_int()] != f.tys[pid] {
					errors.append(
						f"{f.name}: bb{b} edge {e} argument {k} has the wrong type"
					)
				}
			}
		}
	}
}

fn check_def(
	f MirFunc,
	idom,
	def_blk,
	def_pos List[Int],
	b,
	pos Int,
	user,
	v UInt32,
	var errors List[String],
) Void {
	if v == MIR_NONE or v.to_int() >= def_blk.length() { return }

	d := v.to_int()
	if def_blk[d] < 0 { return }

	ok := (
		if def_blk[d] == b {
			def_pos[d] < pos
		} else {
			dominates(idom, def_blk[d], b)
		}
	)
	if not ok {
		errors.append(
			f"{f.name}: bb{b} inst {user} uses v{v}, which does not dominate it"
		)
	}
}
