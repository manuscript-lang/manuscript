// An upper bound on the stack bytes a function's frame takes, so the stack check can
// leave that much room below the limit. A bound, not a layout: the backends lay values
// out differently, and only the check needs to be on the safe side of both.
import (
	MIR_TY_BYTES,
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
	mir_result_err,
	mir_result_ok
) from "./mir.ms"

// A word is the most a scalar takes, and the unit the bound counts a value in.
export WORD Int := 8
// A value of more than two words crosses a call by address, so a copy of it sits in the
// caller's frame.
BY_ADDRESS Int := 16
// Deeper than any real type nests, so a bound stays finite.
MAX_DEPTH Int := 16

fn round_up(n Int) Int => (n + WORD - 1) / WORD * WORD

fn sum_bounds(module MirModule, tys, path List[UInt32]) Int {
	return tys.map(ty => size_bound(module, ty, path)).sum()
}

// The bytes a value of `ty` takes in memory, at most. Every part is rounded up to a
// word, which covers the padding of any backend's layout. `path` holds the types being
// measured: a type that contains itself holds itself behind a box, so reaching it again
// takes one word, not its size again (which a recursive tree would repeat at every
// level).
export fn size_bound(module MirModule, ty UInt32, path List[UInt32]) Int {
	if ty == MIR_TY_VOID { return 0 }
	if path.contains(
		ty
	) { return WORD }
	if path.length() > MAX_DEPTH { return 2 * WORD }

	var next = path.clone()
	next.append(ty)

	if ty >= MIR_TY_RESULT_BASE {
		ok := size_bound(module, mir_result_ok(module, ty), next)
		failure := size_bound(module, mir_result_err(module, ty), next)
		return WORD + ok + failure
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		return WORD + size_bound(module, ty - MIR_TY_NULLABLE_BASE, next)
	}
	if ty >= MIR_TY_FN_BASE { return 2 * WORD }

	if ty >= MIR_TY_PROMISE_BASE {
		inner := module.promise_inners[(ty - MIR_TY_PROMISE_BASE).to_int()]
		return (
			WORD
			+ size_bound(module, inner, next)
			+ size_bound(module, module.error_struct_ty, next)
		)
	}

	if ty >= MIR_TY_MAP_BASE { return 7 * WORD }
	if ty >= MIR_TY_LIST_BASE { return 3 * WORD }

	if ty >= MIR_TY_ENUM_BASE {
		en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
		return WORD + sum_bounds(module, en.flat_field_types, next)
	}

	if ty >= MIR_TY_STRUCT_BASE {
		st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
		if st.is_iface { return 2 * WORD }

		return sum_bounds(module, st.field_types, next)
	}

	if ty == MIR_TY_STRING { return 2 * WORD }
	if ty == MIR_TY_BYTES { return 3 * WORD }

	return WORD
}

// How many bytes of `f`'s frame the stack check must leave room for: a word for every
// value (a register allocator may spill each one), every local's slot, and the copy of
// each call argument or result that crosses by address.
export fn frame_bound(module MirModule, f MirFunc) Int {
	var bytes = sum_bounds(module, f.local_types, [])

	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			if f.tys[i] != MIR_TY_VOID { bytes += WORD }

			op := f.ops[i]
			if op != MOP_CALL and op != MOP_INDIRECT_CALL and op != MOP_IFACE_CALL { continue }

			if size_bound(module, f.tys[i], []) > BY_ADDRESS {
				bytes += size_bound(module, f.tys[i], [])
			}

			for arg in call_args(f, i) {
				copy := size_bound(module, f.tys[arg.to_int()], [])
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
