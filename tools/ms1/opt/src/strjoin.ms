// A chain of string concatenations, with integers written in decimal, becomes one join:
// the parts' lengths are added up, the result is allocated once, and each part is
// copied in. Every concatenation and conversion in between would otherwise allocate a
// string that is dropped at once
// (design/wiki/compiler/concat-chains-become-one-join.md).
import (
	count_inst_uses from "./ops.ms",
	MIR_TY_INT,
	MIR_TY_INT8,
	MIR_TY_STRING,
	MIR_TY_UINT64,
	MOP_INT_TO_STR,
	MOP_STR_CONCAT,
	MOP_STR_JOIN,
	MirFunc from "@mir/mir.ms",
)

// The integer types a part may have: those that fit in signed Int64 for
// msrt_int_format.
fn is_integer_ty(ty UInt32) Bool {
	return ty == MIR_TY_INT or (ty >= MIR_TY_INT8 and ty < MIR_TY_UINT64)
}

// The parts of the value `v` in order: a concatenation or conversion nothing else uses
// is opened up, anything else is one part.
fn parts_of(f &MirFunc, var uses &List[Int], v UInt32, var out &List[UInt32]) Void {
	i := v.to_int()

	if f.ops[i] == MOP_STR_CONCAT and uses[i] == 1 {
		uses[i.to_uint64_wrapping()] = 0
		parts_of(f, uses, f.a[i], out)
		parts_of(f, uses, f.b[i], out)
		return
	}

	if (
		f.ops[i] == MOP_INT_TO_STR and uses[i] == 1
		and is_integer_ty(f.tys[f.a[i].to_int()])
	) {
		uses[i.to_uint64_wrapping()] = 0
		out.append(f.a[i])
		return
	}

	out.append(v)
}

// Joins every maximal chain of two or more concatenations; the values it opened are
// left for the dead-code sweep. Answers whether it changed anything.
export fn fuse_string_joins(var f &MirFunc) Bool {
	var has_concat = false

	for op in f.ops {
		if op == MOP_STR_CONCAT {
			has_concat = true
			break
		}
	}

	if not has_concat { return false }

	var uses = f.ops.map(o => 0)

	for blk in f.blocks {
		for id in blk.insts {
			count_inst_uses(f, id, uses)
		}
		count_inst_uses(f, blk.term, uses)
	}

	var changed = false

	// Outer concatenations first, so a chain is joined once, whole.
	for b in 0..f.blocks.length().to_int_wrapping() {
		n_insts := f.blocks[b].insts.length()

		for k in 0..n_insts {
			id := f.blocks[b].insts[n_insts - 1 - k]
			i := id.to_int()
			if f.ops[i] != MOP_STR_CONCAT or uses[i] == 0 { continue }

			var parts = List[UInt32]()
			uses[i.to_uint64_wrapping()] = 1
			parts_of(f, uses, id, parts)

			// Two plain strings are the runtime's own concatenation.
			if parts.length() < 3 and parts.all(
				p => f.tys[p.to_int()] == MIR_TY_STRING
			) {
				continue
			}

			ex := f.push_extra(parts.length().to_uint32() or 0)
			for p in parts {
				void f.push_extra(p)
			}
			f.ops[i.to_uint64_wrapping()] = MOP_STR_JOIN
			f.a[i.to_uint64_wrapping()] = 0
			f.b[i.to_uint64_wrapping()] = ex
			changed = true
		}
	}

	return changed
}
