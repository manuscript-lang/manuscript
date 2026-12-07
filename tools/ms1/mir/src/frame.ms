// An upper bound on the stack bytes a function's frame takes, so the stack check can
// leave that much room below the limit. A bound, not a layout: the backends lay values
// out differently, and only the check needs to be on the safe side of both.
import (
	MIR_TY_ENUM_BASE,
	MIR_TY_FN_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_CALL,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MirFunc,
	MirModule,
	is_boxed_opt,
	mir_is_bytes,
	mir_result_err,
	mir_result_ok
) from "./mir.ms"

// A word is the most a scalar takes, and the unit the bound counts a value in.
export WORD Int := 8
// A value of more than two words crosses a call by address, so a copy of it sits in the
// caller's frame.
BY_ADDRESS Int := 16

fn round_up(n Int) Int => (n + WORD - 1) / WORD * WORD

// The sizes found so far, by type. A type is entered at one word while it is being
// measured, so a value that reached itself would count that reference as a word.
type Sizes {
	found Map[UInt32, Int]
}

fn var Sizes.of_all(module MirModule, tys List[UInt32]) Int {
	return tys.map(ty => self.of(module, ty)).sum()
}

// The bytes a value of `ty` takes in memory, at most. Every part is rounded up to a
// word, which covers the padding of any backend's layout. A type that contains itself
// is boxed (tools/ms1/mir/src/boxing.ms): its value is one pointer, so the types met
// by value form a graph without cycles (for any type a backend can lay out) and each is
// measured once, however deep or wide it nests.
fn var Sizes.of(module MirModule, ty UInt32) Int {
	if ty == MIR_TY_VOID { return 0 }

	known := self.found.get(ty)
	if known != null { return known }

	self.found[ty] = WORD

	size := self.measure(module, ty)
	self.found[ty] = size
	return size
}

fn var Sizes.measure(module MirModule, ty UInt32) Int {
	if ty >= MIR_TY_NULLABLE_BASE {
		if is_boxed_opt(module, ty) { return WORD }
		return WORD + self.of(module, ty - MIR_TY_NULLABLE_BASE)
	}

	if ty >= MIR_TY_RESULT_BASE {
		ok := self.of(module, mir_result_ok(module, ty))
		failure := self.of(module, mir_result_err(module, ty))
		return WORD + ok + failure
	}

	if ty >= MIR_TY_FN_BASE { return 2 * WORD }

	if ty >= MIR_TY_PROMISE_BASE {
		inner := module.promise_inners[(ty - MIR_TY_PROMISE_BASE).to_int()]
		return WORD + self.of(module, inner) + self.of(module, module.error_struct_ty)
	}

	if ty >= MIR_TY_MAP_BASE { return 7 * WORD }
	if ty >= MIR_TY_LIST_BASE { return 3 * WORD }

	if ty >= MIR_TY_ENUM_BASE {
		en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
		if en.boxed { return WORD }

		return WORD + self.of_all(module, en.flat_field_types)
	}

	if ty >= MIR_TY_STRUCT_BASE {
		st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
		if st.is_iface { return 2 * WORD }

		return self.of_all(module, st.field_types)
	}

	if ty == MIR_TY_STRING { return 2 * WORD }
	if mir_is_bytes(ty) { return 3 * WORD }

	return WORD
}

// How many bytes of `f`'s frame the stack check must leave room for: a word for every
// value (a register allocator may spill each one), the memory of every value of more
// than a word (a backend keeps such a value in the frame, one slot per instruction),
// every local's slot, and the copy of each call argument that crosses by address.
export fn frame_bound(module MirModule, f MirFunc) Int {
	var sizes = Sizes(found: Map[UInt32, Int]())
	var bytes = sizes.of_all(module, f.local_types)

	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()

			if f.tys[i] != MIR_TY_VOID {
				size := sizes.of(module, f.tys[i])
				bytes += if size > WORD { WORD + size } else { WORD }
			}

			op := f.ops[i]
			if op != MOP_CALL and op != MOP_INDIRECT_CALL and op != MOP_IFACE_CALL { continue }

			for arg in call_args(f, i) {
				copy := sizes.of(module, f.tys[arg.to_int()])
				if copy > BY_ADDRESS { bytes += copy }
			}
		}
	}

	return round_up(bytes)
}

// The argument values of the call instruction `i`.
fn call_args(f MirFunc, i Int) List[UInt32] {
	ex := f.b[i].to_int()

	if f.ops[i] == MOP_IFACE_CALL {
		argc := f.extra[ex + 2].to_int()
		return (0..argc).map(k => f.extra[ex + 3 + k])
	}

	argc := f.extra[ex].to_int()
	return (0..argc).map(k => f.extra[ex + 1 + k])
}
