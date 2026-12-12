// Which enums are stored as one pointer to a heap block: the ones that contain
// themselves by value (`enum Tree { Leaf, Node(left, right Tree) }`), as C `ms` lays
// them out (src/compiler/mir/mir_boxing.c). Every other enum stays inline.
import (
	MIR_TY_ENUM_BASE, MIR_TY_LIST_BASE, MIR_TY_NULLABLE_BASE, MIR_TY_RESULT_BASE,
	MIR_TY_STRUCT_BASE, MirModule, mir_result_err, mir_result_ok
) from "./mir.ms"

// What one search for a way back to an enum has seen.
type Walk {
	target Int
	// The enums already decided to be boxed: one pointer, so the search stops there.
	boxed List[Bool]
	seen_structs, seen_enums List[Bool]
}

fn var Walk.reaches_enum(module &MirModule, idx Int) Bool {
	if idx == self.target { return true }
	if self.boxed[idx] or self.seen_enums[idx] { return false }

	self.seen_enums[idx.to_uint64_wrapping()] = true
	return self.reaches_all(module, module.enums[idx].flat_field_types)
}

fn var Walk.reaches_all(module &MirModule, types &List[UInt32]) Bool {
	for ty in types {
		if self.reaches(module, ty) { return true }
	}
	return false
}

// Whether the value of `ty` holds the target inline. Lists, maps, strings, functions
// and promises keep their own storage, so the search stops at them.
fn var Walk.reaches(module &MirModule, ty UInt32) Bool {
	if ty >= MIR_TY_NULLABLE_BASE {
		return self.reaches(module, ty - MIR_TY_NULLABLE_BASE)
	}

	if ty >= MIR_TY_RESULT_BASE {
		ok := mir_result_ok(module, ty)
		err := mir_result_err(module, ty)
		return self.reaches(module, ok) or self.reaches(module, err)
	}

	if ty >= MIR_TY_LIST_BASE { return false }

	if ty >= MIR_TY_ENUM_BASE {
		idx := (ty - MIR_TY_ENUM_BASE).to_int()
		return (
			idx < module.enums.length().to_int_wrapping()
			and self.reaches_enum(module, idx)
		)
	}

	if ty >= MIR_TY_STRUCT_BASE {
		idx := (ty - MIR_TY_STRUCT_BASE).to_int()
		if idx >= module.structs.length().to_int_wrapping() or self.seen_structs[idx] {
			return false
		}

		self.seen_structs[idx.to_uint64_wrapping()] = true

		st := module.structs[idx]
		if st.is_iface { return false }

		for fi in 0..st.field_types.length().to_int_wrapping() {
			is_ptr := (
				fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi]
			)
			if not is_ptr and self.reaches(module, st.field_types[fi]) { return true }
		}
	}

	return false
}

// Resolves any leading `m<mi>__` module-index prefix to `<source_file>::<rest>` so
// boxing decisions are independent of module load order.
fn canonical_type_sort_key(module &MirModule, name &String) String {
	if name.starts_with("m") {
		sep := name.index_of("__")

		if sep != null and sep > 1 {
			mi := name.slice(1, sep).parse_int()

			if (
				mi != null and mi >= 0
				and mi < module.source_files.length().to_int_wrapping()
			) {
				rest := name.slice(sep + 2, name.length())
				return f"{module.source_files[mi]}::{rest}"
			}
		}
	}

	return name.clone()
}

// For each enum of `module`, whether it contains itself by value. Decided in canonical
// alphabetical order so mutually recursive enums break on the same edge regardless of
// declaration or module order.
export fn boxed_enums(module &MirModule) List[Bool] {
	var boxed = module.enums.map(_e => false)
	var order = (0..module.enums.length().to_int_wrapping()).map(i => i)
	keys := module.enums.map(e => canonical_type_sort_key(module, e.name))

	order.sort(
		(a, b) => {
			cmp := keys[a].compare(keys[b])
			if cmp != 0 { return cmp } return (a - b)
		}
	)

	for idx in order {
		var walk = Walk(
			target: idx, boxed: boxed.clone(),
			seen_structs: module.structs.map(_s => false),
			seen_enums: module.enums.map(_e => false)
		)
		walk.seen_enums[idx.to_uint64_wrapping()] = true
		boxed[idx.to_uint64_wrapping()] = walk.reaches_all(
			module, module.enums[idx].flat_field_types
		)
	}

	return boxed
}

// What one search for a way back to an optional has seen. `target` is the optional's
// type; a boxed enum or an optional decided boxed is one pointer, so the search stops
// there. Results are not followed, as in C `ms` (`mir_boxing_opt`).
type OptWalk {
	target UInt32
	decided List[UInt32]
	seen_structs, seen_enums List[Bool]
}

fn var OptWalk.reaches(module &MirModule, ty UInt32) Bool {
	if ty == self.target { return true }

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		if self.decided.contains(inner) { return false }

		return self.reaches(module, inner)
	}

	if ty >= MIR_TY_LIST_BASE { return false }

	if ty >= MIR_TY_ENUM_BASE {
		idx := (ty - MIR_TY_ENUM_BASE).to_int()
		if (
			idx >= module.enums.length().to_int_wrapping() or module.enums[idx].boxed
			or self.seen_enums[idx]
		) {
			return false
		}

		self.seen_enums[idx.to_uint64_wrapping()] = true
		for field in module.enums[idx].flat_field_types {
			if self.reaches(module, field) { return true }
		}
		return false
	}

	if ty >= MIR_TY_STRUCT_BASE {
		idx := (ty - MIR_TY_STRUCT_BASE).to_int()
		if idx >= module.structs.length().to_int_wrapping() or self.seen_structs[idx] {
			return false
		}

		self.seen_structs[idx.to_uint64_wrapping()] = true

		st := module.structs[idx]
		if st.is_iface { return false }

		for fi in 0..st.field_types.length().to_int_wrapping() {
			is_ptr := (
				fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi]
			)
			if not is_ptr and self.reaches(module, st.field_types[fi]) { return true }
		}
	}

	return false
}

// Whether the optional of `inner` contains itself by value, given the optionals decided
// boxed so far.
fn opt_contains_itself(module &MirModule, inner UInt32, decided &List[UInt32]) Bool {
	var walk = OptWalk(
		target: MIR_TY_NULLABLE_BASE + inner, decided: decided.clone(),
		seen_structs: module.structs.map(_s => false),
		seen_enums: module.enums.map(_e => false)
	)
	return walk.reaches(module, inner)
}

// The inner types whose optional contains itself by value, tried structs first and then
// enums, in canonical alphabetical order. When two optionals reach each other, the
// first in canonical order is boxed regardless of declaration or module order.
export fn boxed_opts(module &MirModule) List[UInt32] {
	var decided = List[UInt32]()
	var sorder = (0..module.structs.length().to_int_wrapping()).map(i => i)
	skeys := module.structs.map(s => canonical_type_sort_key(module, s.name))

	sorder.sort(
		(a, b) => {
			cmp := skeys[a].compare(skeys[b])
			if cmp != 0 { return cmp } return (a - b)
		}
	)

	for idx in sorder {
		inner := MIR_TY_STRUCT_BASE + (idx.to_uint32() or 0)
		if opt_contains_itself(module, inner, decided) {
			decided.append(inner)
		}
	}

	var eorder = (0..module.enums.length().to_int_wrapping()).map(i => i)
	ekeys := module.enums.map(e => canonical_type_sort_key(module, e.name))

	eorder.sort(
		(a, b) => {
			cmp := ekeys[a].compare(ekeys[b])
			if cmp != 0 { return cmp } return (a - b)
		}
	)

	for idx in eorder {
		inner := MIR_TY_ENUM_BASE + (idx.to_uint32() or 0)
		if opt_contains_itself(module, inner, decided) {
			decided.append(inner)
		}
	}

	return decided
}
