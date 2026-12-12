// Structural and CFG verifier for packed SoA MIR.
import (
	build_cfg from "./cfg.ms",
	MIR_NONE,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_CALL,
	MOP_DROP,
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

export fn verify_mir(module &MirModule) List[String] {
	var errors = List[String]()
	fn_count := module.funcs.length()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		blk_count := f.blocks.length()
		for k in 0..f.scopes.length().to_int_wrapping() {
			if f.scopes[k].parent.to_int() > k {
				errors.append(
					f"{f.name}: scope {k + 1} has parent {f.scopes[k].parent} that is not before it"
				)
			}
		}
		for k in 0..f.inst_scopes.length().to_int_wrapping() {
			if f.inst_scopes[k].to_int() > f.scopes.length().to_int_wrapping() {
				errors.append(
					f"{f.name}: inst {k} has scope {f.inst_scopes[k]} out of range"
				)
			}
		}

		loc_count := f.local_types.length()

		for b_idx in 0..blk_count {
			for inst in f.blocks[b_idx].insts {
				if f.ops[inst.to_int()] != MOP_DROP { continue }

				lid := f.a[inst.to_int()].to_int()

				// An assignment to a `var` parameter drops the value it overwrites.
				is_var_param := (
					lid < f.param_is_var.length().to_int_wrapping()
					and f.param_is_var[lid]
				)
				if (
					lid < f.owner_locals.length().to_int_wrapping()
					and not f.owner_locals[lid] and not is_var_param
				) {
					errors.append(
						f"{f.name}: bb{b_idx} drops local {lid}, which is a view or a copy and owns nothing"
					)
				}
			}
		}

		for b_idx in 0..blk_count {
			blk := f.blocks[b_idx]

			for inst in blk.insts {
				op := f.ops[inst.to_int()]
				if (
					op == MOP_CALL
					and f.a[inst.to_int()].to_int() >= fn_count.to_int_wrapping()
				) {
					errors.append(f"{f.name}: bb{b_idx} calls out-of-range function id")
				}
				if (
					(
						op == MOP_LOCAL_LOAD or op == MOP_LOCAL_STORE
						or op == MOP_LOCAL_ADDR
					)
					and f.a[
						inst.to_int()
					].to_int() >= loc_count.to_int_wrapping()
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
				if f.a[blk.term.to_int()].to_int() >= blk_count.to_int_wrapping() {
					errors.append(f"{f.name}: bb{b_idx} jmp target out of range")
				}
			} else if top == MOP_BRIF {
				ex := f.b[blk.term.to_int()].to_int()
				if (
					f.extra[ex].to_int() >= blk_count.to_int_wrapping()
					or f.extra[ex + 1].to_int() >= blk_count.to_int_wrapping()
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

fn dominates(idom &List[Int], a, b Int) Bool {
	var cur = b

	while cur != a {
		if cur <= 0 or idom[cur] < 0 { return false }

		cur = idom[cur]
	}

	return true
}

// Block parameters come first, each edge passes what its target takes, and every value
// is defined where it dominates its uses.
fn verify_ssa(f &MirFunc, var errors &List[String]) Void {
	n := f.blocks.length()
	idom := build_cfg(f).idom
	var def_blk = [-1].repeated(f.ops.length())
	var def_pos = [0].repeated(f.ops.length())
	if block_param_count(f, 0) > 0 {
		errors.append(f"{f.name}: the entry block has parameters")
	}

	for b in 0..n {
		var in_params = true

		for k in 0..f.blocks[b].insts.length().to_int_wrapping() {
			id := f.blocks[b].insts[k].to_int()
			def_blk[id.to_uint64_wrapping()] = b.to_int_wrapping()
			def_pos[id.to_uint64_wrapping()] = k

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

		for k in 0..blk.insts.length().to_int_wrapping() {
			id := blk.insts[k]
			for v in operands_of(f, id) {
				check_def(
					f, idom, def_blk, def_pos, b.to_int_wrapping(), k, id, v, errors
				)
			}
		}

		if blk.term == MIR_NONE { continue }

		for v in operands_of(f, blk.term) {
			check_def(
				f, idom, def_blk, def_pos, b.to_int_wrapping(),
				blk.insts.length().to_int_wrapping(), blk.term, v, errors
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
			want := if e < targets.length().to_int_wrapping() {
				block_param_count(f, targets[e])
			} else {
				0
			}

			if args.length().to_int_wrapping() != want {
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
	f &MirFunc, idom, def_blk, def_pos &List[Int], b, pos Int, user, v UInt32,
	var errors &List[String]
) Void {
	if v == MIR_NONE or v.to_int() >= def_blk.length().to_int_wrapping() { return }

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
