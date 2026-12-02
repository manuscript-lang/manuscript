// A type as source writes it, for tools that show types to people (hover, hints).
import (
	HirModule from "./hir.ms",
	enum_idx,
	fn_ty_idx,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	list_idx,
	map_idx,
	nullable_inner,
	promise_idx,
	result_ok,
	set_idx,
	struct_idx,
	type_display from "./types.ms",
)

export fn type_show(hir HirModule, ty UInt32) String {
	if is_result_ty(ty) { return f"{type_show(hir, result_ok(ty))}!" }
	if is_nullable_ty(ty) { return f"{type_show(hir, nullable_inner(ty))}?" }
	if is_struct_ty(ty) { return hir.structs[struct_idx(ty)].name.clone() }
	if is_enum_ty(ty) { return hir.enums[enum_idx(ty)].name.clone() }
	if is_list_ty(ty) { return f"List[{type_show(hir, hir.list_elems[list_idx(ty)])}]" }
	if is_set_ty(ty) { return f"Set[{type_show(hir, hir.map_keys[set_idx(ty)])}]" }
	if is_promise_ty(ty) {
		return f"Promise[{type_show(hir, hir.promise_inners[promise_idx(ty)])}]"
	}

	if is_map_ty(ty) {
		i := map_idx(ty)
		return f"Map[{type_show(hir, hir.map_keys[i])}, {type_show(hir, hir.map_vals[i])}]"
	}

	if is_fn_ty(ty) {
		i := fn_ty_idx(ty)
		params := hir.fn_sig_params[i].map(p => type_show(hir, p)).join(", ")
		return f"fn({params}) {type_show(hir, hir.fn_sig_rets[i])}"
	}

	return type_display(ty)
}
