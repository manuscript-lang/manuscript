// Whether a value of a type owns heap data and so needs a drop, computed once per
// module. A record or enum owns when it is a word record (BigInt), a boxed enum, or has
// an owned field or payload that owns; that is a least fixed point over the type graph,
// so a type that reaches itself is decided exactly and no depth cutoff is needed.
import (
	MIR_TY_ENUM_BASE, MIR_TY_FN_BASE, MIR_TY_LIST_BASE, MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE, MIR_TY_PROMISE_BASE, MIR_TY_RESULT_BASE, MIR_TY_SET_BASE,
	MIR_TY_STRING, MIR_TY_STRUCT_BASE, MirModule, MirStruct, is_boxed_opt, mir_is_bytes,
	mir_result_err, mir_result_ok
) from "./mir.ms"

// Whether field `fi` is stored by address or only looks at a value another owner drops.
export fn struct_field_unowned(st &MirStruct, fi Int) Bool {
	if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi] {
		return true
	}
	return fi < st.field_looks.length().to_int_wrapping() and st.field_looks[fi]
}

// `ty` owns under the answers so far for records and enums.
fn owns_under(module &MirModule, structs, enums &List[Bool], ty UInt32) Bool {
	if ty == MIR_TY_STRING or mir_is_bytes(ty) { return true }
	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_PROMISE_BASE { return true }
	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_RESULT_BASE { return true }

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		return si < structs.length().to_int_wrapping() and structs[si]
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		return ei < enums.length().to_int_wrapping() and enums[ei]
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		// A boxed optional is a heap block whatever it holds: dropping it frees the
		// block.
		if is_boxed_opt(module, ty) { return true }
		return owns_under(module, structs, enums, ty - MIR_TY_NULLABLE_BASE)
	}

	if ty >= MIR_TY_RESULT_BASE {
		return (
			owns_under(module, structs, enums, mir_result_ok(module, ty))
			or owns_under(module, structs, enums, mir_result_err(module, ty))
		)
	}

	return false
}

fn struct_owns(module &MirModule, structs, enums &List[Bool], si Int) Bool {
	st := module.structs[si]
	if st.is_iface { return true }
	if st.is_word { return not st.is_foreign }

	for fi in 0..st.field_types.length().to_int_wrapping() {
		if struct_field_unowned(st, fi) { continue }
		if owns_under(module, structs, enums, st.field_types[fi]) { return true }
	}

	return false
}

fn enum_owns(module &MirModule, structs, enums &List[Bool], ei Int) Bool {
	en := module.enums[ei]
	if en.boxed { return true }

	for ft in en.flat_field_types {
		if owns_under(module, structs, enums, ft) { return true }
	}
	return false
}

// Fills `owns_structs` and `owns_enums`. Answers only turn from false to true, so the
// loop stops after at most one round per type and usually after two.
export fn mark_owners(var module &MirModule) Void {
	var structs = (0..module.structs.length().to_int_wrapping()).map(i => false)
	var enums = (0..module.enums.length().to_int_wrapping()).map(i => false)
	var changed = true

	while changed {
		changed = false

		for si in 0..structs.length().to_int_wrapping() {
			if structs[si] or not struct_owns(module, structs, enums, si) { continue }

			structs[si.to_uint64_wrapping()] = true
			changed = true
		}

		for ei in 0..enums.length().to_int_wrapping() {
			if enums[ei] or not enum_owns(module, structs, enums, ei) { continue }

			enums[ei.to_uint64_wrapping()] = true
			changed = true
		}
	}

	module.owns_structs = structs
	module.owns_enums = enums
}

// Whether the answers in `module` cover every record and enum.
export fn owners_marked(module &MirModule) Bool {
	return (
		module.owns_structs.length() == module.structs.length()
		and module.owns_enums.length() == module.enums.length()
	)
}

// Whether a value of `ty` owns heap data. A module whose answers were not marked is
// worked out here, which is correct but repeats the search on every call.
export fn type_needs_drop(module &MirModule, ty UInt32) Bool {
	if owners_marked(module) {
		return owns_under(module, module.owns_structs, module.owns_enums, ty)
	}

	var copy = MirModule(
		funcs: [], structs: module.structs.clone(), enums: module.enums.clone(),
		result_oks: module.result_oks.clone(), result_errs: module.result_errs.clone(),
		error_struct_ty: module.error_struct_ty, boxed_opts: module.boxed_opts.clone()
	)
	mark_owners(copy)
	return owns_under(copy, copy.owns_structs, copy.owns_enums, ty)
}

// Whether a record owns heap data.
export fn struct_needs_drop(module &MirModule, si Int) Bool {
	if si < 0 or si >= module.structs.length().to_int_wrapping() { return false }
	return type_needs_drop(module, MIR_TY_STRUCT_BASE + (si.to_uint32() or 0))
}

// Whether an enum owns heap data.
export fn enum_needs_drop(module &MirModule, ei Int) Bool {
	if ei < 0 or ei >= module.enums.length().to_int_wrapping() { return false }
	return type_needs_drop(module, MIR_TY_ENUM_BASE + (ei.to_uint32() or 0))
}

fn push_type_children(module &MirModule, ty UInt32, var work &List[UInt32]) Void {
	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()

		if si >= 0 and si < module.structs.length().to_int_wrapping() {
			st := module.structs[si]

			for fi in 0..st.field_types.length().to_int_wrapping() {
				if struct_field_unowned(st, fi) { continue }

				work.append(st.field_types[fi])
			}
		}

		return
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= 0 and ei < module.enums.length().to_int_wrapping() {
			work.extend(module.enums[ei].flat_field_types)
		}
		return
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		li := (ty - MIR_TY_LIST_BASE).to_int()
		if li >= 0 and li < module.list_elems.length().to_int_wrapping() {
			work.append(module.list_elems[li])
		}
		return
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		mi := (ty - MIR_TY_MAP_BASE).to_int()
		if mi >= 0 and mi < module.map_keys.length().to_int_wrapping() {
			work.append(module.map_keys[mi])
		}
		if mi >= 0 and mi < module.map_vals.length().to_int_wrapping() {
			work.append(module.map_vals[mi])
		}
		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		work.append(ty - MIR_TY_NULLABLE_BASE)
		return
	}

	if ty >= MIR_TY_RESULT_BASE {
		work.append(mir_result_ok(module, ty))
		work.append(mir_result_err(module, ty))
	}
}

// Whether `start_ty` reaches itself through owned fields, variants, collections,
// optionals, or results. Recursive drop/copy glue needs stack-growth checks so deep
// trees or linked chains do not overflow a promise task's stack segment.
export fn type_is_recursive(module &MirModule, start_ty UInt32) Bool {
	var work = List[UInt32]()
	var seen = Set[UInt32]()
	push_type_children(module, start_ty, work)

	while not work.is_empty() {
		cur := work.pop() or 0
		if cur == start_ty { return true }
		if seen.contains(cur) { continue }

		seen.add(cur)
		push_type_children(module, cur, work)
	}

	return false
}

// Whether dropping a value of `ty` can run code that is not this function's own: a
// closure's captures, a promise, or an interface box (its glue calls the held value's
// `close`) anywhere inside it. Any other drop only frees memory, so it cannot park or
// fault.
export fn drop_runs_user_code(module &MirModule, ty UInt32) Bool {
	var work = [ty]
	var seen = Set[UInt32]()

	while not work.is_empty() {
		cur := work.pop() or 0
		if seen.contains(cur) { continue }

		seen.add(cur)
		if cur >= MIR_TY_PROMISE_BASE and cur < MIR_TY_RESULT_BASE { return true }

		// A set's elements are not listed beside the map tables; take the safe answer.
		if cur >= MIR_TY_SET_BASE and cur < MIR_TY_PROMISE_BASE { return true }

		if cur >= MIR_TY_STRUCT_BASE and cur < MIR_TY_ENUM_BASE {
			si := (cur - MIR_TY_STRUCT_BASE).to_int()
			if (
				si >= module.structs.length().to_int_wrapping()
				or module.structs[si].is_iface
			) {
				return true
			}
		}

		push_type_children(module, cur, work)
	}

	return false
}
