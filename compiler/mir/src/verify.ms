// Structural and CFG verifier for packed SoA MIR.
import MIR_NONE, MOP_BRIF, MOP_CALL, MOP_JMP, MOP_RET, MirModule from "./mir.ms"

export fn verify_mir(module MirModule) List[String] {
	var errors = List[String]()
	fn_count := module.funcs.length()

	for f in module.funcs {
		if f.is_extern { continue }

		blk_count := f.blocks.length()

		if blk_count == 0 {
			errors.append(f"{f.name}: function has no basic blocks")
			continue
		}

		for b_idx in 0..blk_count {
			blk := f.blocks[b_idx]

			for inst in blk.insts {
				op := f.ops[inst.to_int()]
				if op == MOP_CALL and f.a[inst.to_int()].to_int() >= fn_count {
					errors.append(f"{f.name}: bb{b_idx} calls out-of-range function id")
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
	}

	return errors
}
