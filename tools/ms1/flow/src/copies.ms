// Which types copy: scalars, data records, C pointers, and enums whose cases carry
// nothing. The one rule the ownership walk and drop placement both ask; a copy is
// never moved or dropped.
import (
	HirModule from "@hir/hir.ms",
	TY_BOOL,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT8,
	TY_NEVER,
	TY_NULL,
	TY_UINT64,
	TY_VOID,
	enum_idx,
	is_enum_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_result_ty,
	is_struct_ty,
	list_idx,
	map_idx,
	nullable_inner,
	result_idx,
	struct_idx from "@hir/types.ms",
)

fn scalar_copies(ty UInt32) Bool {
	if (
		ty == TY_ERROR or ty == TY_NEVER or ty == TY_VOID or ty == TY_BOOL
		or ty == TY_NULL
	) {
		return true
	}
	if ty == TY_INT or (ty >= TY_INT8 and ty <= TY_UINT64) { return true }

	return ty == TY_FLOAT32 or ty == TY_FLOAT64
}

fn type_copies_depth(hir &HirModule, ty UInt32, depth Int) Bool {
	if depth > 16 { return false }
	if is_nullable_ty(ty) {
		return type_copies_depth(hir, nullable_inner(ty), depth + 1)
	}

	if is_struct_ty(ty) {
		st := hir.structs[struct_idx(ty)]
		if st.is_iface { return false }

		// A runtime object held as one word moves; a C pointer (`Ptr`) is an address
		// and copies.
		if st.is_word { return st.is_c_ptr }
		if st.is_data { return true }
		if st.field_borrows.any(b => b) { return false }
		if st.field_types.is_empty() { return true }

		for ft in st.field_types {
			if not type_copies_depth(hir, ft, depth + 1) { return false }
		}
		return true
	}

	if is_enum_ty(ty) {
		en := hir.enums[enum_idx(ty)]
		for ft in en.flat_field_types {
			if not type_copies_depth(hir, ft, depth + 1) { return false }
		}
		return true
	}

	return scalar_copies(ty)
}

export fn type_copies(hir &HirModule, ty UInt32) Bool {
	return type_copies_depth(hir, ty, 0)
}

// A type that holds a `&` field (or a list of them): a value of it looks at what it was
// built from.
export fn type_looks(hir &HirModule, ty UInt32) Bool {
	if is_list_ty(ty) { return type_looks(hir, hir.list_elems[list_idx(ty)]) }
	if not is_struct_ty(ty) { return false }

	for look in hir.structs[struct_idx(ty)].field_borrows {
		if look { return true }
	}
	return false
}

// Struct IDs in `hir` that define a single-receiver `close()` method.
export fn close_structs(hir &HirModule) Set[UInt32] {
	var close_names = Set[String]()
	for f in hir.funcs {
		if f.name.ends_with("__close") and f.param_types.length() == 1 {
			close_names.add(f.name.clone())
		}
	}

	var found = Set[UInt32]()
	if close_names.is_empty() { return found }

	for s in hir.structs {
		if not s.is_iface and close_names.contains(f"{s.name}__close") {
			found.add(s.id)
		}
	}
	return found
}

// Whether a value of `ty` owns a resource with a `close()` method (directly or inside
// a record, enum, list, map, nullable, or result).
export fn type_has_close(
	hir &HirModule, close_st &Set[UInt32], ty UInt32, depth Int
) Bool {
	if close_st.is_empty() or depth >= 8 { return false }

	if is_struct_ty(ty) {
		si := struct_idx(ty)
		if si >= hir.structs.length().to_int_wrapping() { return false }

		st := hir.structs[si]
		if st.is_iface { return false }
		if close_st.contains(st.id) { return true }

		for fi in 0..st.field_types.length().to_int_wrapping() {
			if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi] {
				continue
			}
			if fi < st.field_borrows.length().to_int_wrapping() and st.field_borrows[fi] {
				continue
			}
			if type_has_close(hir, close_st, st.field_types[fi], depth + 1) {
				return true
			}
		}

		return false
	}

	if is_enum_ty(ty) {
		ei := enum_idx(ty)
		if ei >= hir.enums.length().to_int_wrapping() { return false }

		for ft in hir.enums[ei].flat_field_types {
			if type_has_close(hir, close_st, ft, depth + 1) { return true }
		}
		return false
	}

	if is_list_ty(ty) {
		li := list_idx(ty)
		return (
			li < hir.list_elems.length().to_int_wrapping()
			and type_has_close(hir, close_st, hir.list_elems[li], depth + 1)
		)
	}

	if is_map_ty(ty) {
		mi := map_idx(ty)
		return (
			mi < hir.map_vals.length().to_int_wrapping()
			and type_has_close(hir, close_st, hir.map_vals[mi], depth + 1)
		)
	}

	if is_nullable_ty(ty) {
		return type_has_close(hir, close_st, nullable_inner(ty), depth + 1)
	}

	if is_result_ty(ty) {
		ri := result_idx(ty)
		if ri >= hir.result_oks.length().to_int_wrapping() { return false }

		return (
			type_has_close(hir, close_st, hir.result_oks[ri], depth + 1)
			or type_has_close(hir, close_st, hir.result_errs[ri], depth + 1)
		)
	}

	return false
}
