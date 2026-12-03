// Which types copy: scalars, data records, and enums whose cases carry nothing. The one
// rule the ownership walk and drop placement both ask; a copy is never moved or
// dropped.
import (
	HirModule from "@hir/hir.ms",
	TY_BOOL,
	TY_BYTES,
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
	is_nullable_ty,
	is_struct_ty,
	list_idx,
	nullable_inner,
	struct_idx from "@hir/types.ms",
)

fn scalar_copies(ty UInt32) Bool {
	if (
		ty == TY_ERROR
		or ty == TY_NEVER
		or ty == TY_VOID
		or ty == TY_BOOL
		or ty == TY_NULL
	) {
		return true
	}
	if ty == TY_INT or (ty >= TY_INT8 and ty <= TY_UINT64) { return true }

	return ty == TY_FLOAT32 or ty == TY_FLOAT64
}

export fn type_copies(hir HirModule, ty UInt32) Bool {
	if is_nullable_ty(ty) { return type_copies(hir, nullable_inner(ty)) }
	if ty == TY_BYTES { return true }

	if is_struct_ty(ty) {
		st := hir.structs[struct_idx(ty)]
		if st.is_word { return false }

		return st.is_data
	}

	if is_enum_ty(ty) {
		en := hir.enums[enum_idx(ty)]
		return en.is_data or en.flat_field_types.is_empty()
	}

	return scalar_copies(ty)
}

// A type that holds a `&` field (or a list of them): a value of it looks at what it was
// built from.
export fn type_looks(hir HirModule, ty UInt32) Bool {
	if is_list_ty(ty) { return type_looks(hir, hir.list_elems[list_idx(ty)]) }
	if not is_struct_ty(ty) { return false }

	for look in hir.structs[struct_idx(ty)].field_borrows {
		if look { return true }
	}
	return false
}
