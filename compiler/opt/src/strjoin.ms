// A chain of string concatenations, with integers written in decimal, becomes one join:
// the parts' lengths are added up, the result is allocated once, and each part is
// copied in. Every concatenation and conversion in between would otherwise allocate a
// string that is dropped at once
// (design/wiki/compiler/concat-chains-become-one-join.md).
import (
	MIR_NONE,
	MIR_TY_INT,
	MIR_TY_INT8,
	MIR_TY_STRING,
	MIR_TY_UINT64,
	MOP_INT_TO_STR,
	MOP_STR_CONCAT,
	MOP_STR_JOIN,
	MirFunc from "@mir/mir.ms",
	operands_of from "@mir/operands.ms",
)

// The integer types a part may have: those that fit in signed Int64 for
// msrt_int_format.
fn is_integer_ty(ty UInt32) Bool {
	return ty == MIR_TY_INT or (ty >= MIR_TY_INT8 and ty < MIR_TY_UINT64)
}

// The parts of the value `v` in order: a concatenation or conversion nothing else uses
// is opened up, anything else is one part.
fn parts_of(f MirFunc, var uses List[Int], v UInt32, var out List[UInt32]) Void {
	i := v.to_int()

	if f.ops[i] == MOP_STR_CONCAT and uses[i] == 1 {
		uses[i] = 0
		parts_of(f, uses, f.a[i], out)
		parts_of(f, uses, f.b[i], out)
		return
	}

	if (
		f.ops[i] == MOP_INT_TO_STR
		and uses[i] == 1
		and is_integer_ty(f.tys[f.a[i].to_int()])
	) {
		uses[i] = 0
		out.append(f.a[i])
		return
	}

	out.append(v)
}

// Joins every maximal chain of two or more concatenations; the values it opened are
// left for the dead-code sweep. Answers whether it changed anything.
export fn fuse_string_joins(var f MirFunc) Bool {
	var uses = f.ops.map(o => 0)

	for blk in f.blocks {
		for id in blk.insts {
			for x in operands_of(f, id) {
				if x != MIR_NONE { uses[x.to_int()] = uses[x.to_int()] + 1 }
			}
		}
		for x in operands_of(f, blk.term) {
			if x != MIR_NONE { uses[x.to_int()] = uses[x.to_int()] + 1 }
		}
	}

	var changed = false

	// Outer concatenations first, so a chain is joined once, whole.
	for b in 0..f.blocks.length() {
		insts := f.blocks[b].insts.clone()

		for k in 0..insts.length() {
			id := insts[insts.length() - 1 - k]
			i := id.to_int()
			if f.ops[i] != MOP_STR_CONCAT or uses[i] == 0 { continue }

			var parts = List[UInt32]()
			uses[i] = 1
			parts_of(f, uses, id, parts)

			// Two plain strings are the runtime's own concatenation.
			if parts.length() < 3 and parts.all(
				p => f.tys[p.to_int()] == MIR_TY_STRING
			) {
				continue
			}

			ex := f.push_extra(parts.length().to_uint32() or 0)
			for p in parts {
				_e := f.push_extra(p)
			}
			f.ops[i] = MOP_STR_JOIN
			f.a[i] = 0
			f.b[i] = ex
			changed = true
		}
	}

	return changed
}
