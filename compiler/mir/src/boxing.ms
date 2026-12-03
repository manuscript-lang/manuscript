// Which enums are stored as one pointer to a heap block: the ones that contain
// themselves by value (`enum Tree { Leaf, Node(left, right Tree) }`), as C `ms` lays
// them out (src/compiler/mir/mir_boxing.c). Every other enum stays inline.
import (
	MIR_TY_ENUM_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRUCT_BASE,
	MirModule,
	mir_result_err,
	mir_result_ok
) from "./mir.ms"

// What one search for a way back to an enum has seen.
type Walk {
	target Int
	// The enums already decided to be boxed: one pointer, so the search stops there.
	boxed List[Bool]
	seen_structs, seen_enums List[Bool]
}

fn var Walk.reaches_enum(module MirModule, idx Int) Bool {
	if idx == self.target { return true }
	if self.boxed[idx] or self.seen_enums[idx] { return false }

	self.seen_enums[idx] = true
	return self.reaches_all(module, module.enums[idx].flat_field_types)
}

fn var Walk.reaches_all(module MirModule, types List[UInt32]) Bool {
	for ty in types {
		if self.reaches(module, ty) { return true }
	}
	return false
}

// Whether the value of `ty` holds the target inline. Lists, maps, strings, functions
// and promises keep their own storage, so the search stops at them.
fn var Walk.reaches(module MirModule, ty UInt32) Bool {
	if ty >= MIR_TY_RESULT_BASE {
		ok := mir_result_ok(module, ty)
		err := mir_result_err(module, ty)
		return self.reaches(module, ok) or self.reaches(module, err)
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		return self.reaches(module, ty - MIR_TY_NULLABLE_BASE)
	}
	if ty >= MIR_TY_LIST_BASE { return false }

	if ty >= MIR_TY_ENUM_BASE {
		idx := (ty - MIR_TY_ENUM_BASE).to_int()
		return idx < module.enums.length() and self.reaches_enum(module, idx)
	}

	if ty >= MIR_TY_STRUCT_BASE {
		idx := (ty - MIR_TY_STRUCT_BASE).to_int()
		if idx >= module.structs.length() or self.seen_structs[idx] { return false }

		self.seen_structs[idx] = true

		st := module.structs[idx]
		if st.is_iface { return false }

		for fi in 0..st.field_types.length() {
			is_ptr := fi < st.field_is_ptr.length() and st.field_is_ptr[fi]
			if not is_ptr and self.reaches(
				module,
				st.field_types[fi],
			) { return true }
		}
	}

	return false
}

// For each enum of `module`, whether it contains itself by value. Linear in the type
// graph for each enum, and decided once.
export fn boxed_enums(module MirModule) List[Bool] {
	var boxed = module.enums.map(_e => false)

	for idx in 0..module.enums.length() {
		var walk = Walk(
			target: idx,
			boxed: boxed.clone(),
			seen_structs: module.structs.map(_s => false),
			seen_enums: module.enums.map(_e => false),
		)
		walk.seen_enums[idx] = true
		boxed[idx] = walk.reaches_all(module, module.enums[idx].flat_field_types)
	}

	return boxed
}
