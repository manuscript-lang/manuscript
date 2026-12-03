// Whether a type satisfies a bound, and C's words when it does not. Port of
// src/compiler/check/{bounds,properties}.c; see
// design/proposals/self-hosted-bound-checking.md.
import (
	Checker from "./check_state.ms",
	type_show from "./type_show.ms",
	TY_FLOAT32,
	TY_FLOAT64,
	enum_idx,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_set_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "./types.ms",
)

// Whether every part of `ty` is Hashable. A type under test is not: a recursive value
// has no finite hash.
fn hashable_in(var cx Checker, ty UInt32, seen List[UInt32]) Bool {
	if ty == TY_FLOAT32 or ty == TY_FLOAT64 or is_fn_ty(ty) { return false }
	if is_list_ty(ty) or is_map_ty(ty) or is_set_ty(ty) { return false }
	if is_nullable_ty(ty) { return hashable_in(cx, nullable_inner(ty), seen) }
	if seen.contains(
		ty
	) { return false }
	if cx.needs_close(ty) { return false }

	var parts = List[UInt32]()

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		if sid < 0 or sid >= cx.hir.structs.length() { return true }

		parts = cx.hir.structs[sid].field_types.clone()
	} else if is_enum_ty(ty) {
		eid := enum_idx(ty)
		if eid < 0 or eid >= cx.hir.enums.length() { return true }

		parts = cx.hir.enums[eid].flat_field_types.clone()
	}

	var below = seen.clone()
	below.append(ty)
	return parts.all(p => hashable_in(cx, p, below))
}

export fn hashable(var cx Checker, ty UInt32) Bool => hashable_in(cx, ty, [])

// C's words for a type that is not Hashable.
export fn not_hashable(var cx Checker, ty UInt32, alternative String) String {
	shown := type_show(cx.hir, ty)
	lead := f"{shown} does not satisfy Hashable; "
	if ty == TY_FLOAT32 or ty == TY_FLOAT64 {
		return f"{lead}{shown} has no Hashable implementation, so wrap it in a type with an Int or String key, or use Decimal"
	}
	if is_list_ty(ty) or is_map_ty(ty) or is_set_ty(ty) {
		return f"{lead}collections have no Hashable implementation, so use a type as the key or join the elements into a String"
	}
	if cx.needs_close(ty) {
		return f"{lead}it is or holds a Closeable resource, which is closed once by its owner and cannot be a set element or map key; key on a plain value such as an Int id instead"
	}
	if is_struct_ty(ty) or is_enum_ty(ty) {
		return f"{lead}give {shown} the methods Hashable declares, or {alternative}"
	}

	return f"{lead}{alternative}"
}
