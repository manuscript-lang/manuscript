// Whether a type satisfies a bound, and C's words when it does not. Port of
// src/compiler/check/{bounds,properties}.c; see
// design/proposals/self-hosted-bound-checking.md.
import (
	data_blocker, data_message from "./check_data.ms",
	Checker from "./check_state.ms",
	receiver_bounds,
	receiver_first_params,
	type_set_members from "./intrinsic_members.ms",
	member_names from "./member_hint.ms",
	declared_name, type_show from "./type_show.ms",
	TY_BOOL,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_STRING,
	enum_idx,
	is_enum_ty,
	is_float_type,
	is_fn_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_set_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	AST_NONE, Ast, NK_FN_DECL, TypeParamInfo from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// Whether `ty` is the prelude interface stand-in `name` used when specialising a
// bounded type parameter (`[T Hashable]` -> `Hashable`).
fn is_bound_iface(cx &Checker, ty UInt32, name &String) Bool {
	if not is_struct_ty(ty) or cx.is_free_type_variable(ty) { return false }

	sid := struct_idx(ty)
	return (
		sid >= 0 and sid < cx.hir.structs.length().to_int_wrapping()
		and cx.hir.structs[sid].is_iface
		and declared_name(cx.hir.structs[sid].name) == name
	)
}

// Whether `ty` is a synthetic type variable created for a bounded type parameter
// (`[T Equal]`, `[T Hashable & Clonable]`, `[T Comparable]`) when its bound was not
// resolved to a concrete interface struct.
export fn is_bounded_type_var(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) or cx.is_free_type_variable(ty) { return false }

	sid := struct_idx(ty)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return false }

	st := cx.hir.structs[sid]
	return (
		st.is_iface and not st.unbounded
		and sid < cx.struct_decl_nodes.length().to_int_wrapping()
		and cx.struct_decl_nodes[sid] == AST_NONE and st.generic_base == null
	)
}

fn append_param_bounds(
	ast &Ast, decl UInt32, target &String, var out &List[String]
) Void {
	for info in ast.type_param_info(decl) {
		if info.name != target { continue }

		for bnode in info.bounds {
			if ast.lhs(bnode) == 0 { continue }

			bname := ast.strings.get(ast.lhs(bnode)).clone()
			if not out.contains(bname) { out.append(bname) }
		}
	}
}

fn append_struct_bounds(
	cx &Checker, rsid Int, ty UInt32, tname &String, var out &List[String]
) Void {
	if rsid < 0 or rsid >= cx.hir.structs.length().to_int_wrapping() { return }

	base := cx.hir.structs[rsid].generic_base
	if base == null { return }

	bi := base.to_int()
	if (
		bi >= cx.struct_decl_nodes.length().to_int_wrapping()
		or bi >= cx.struct_mod_ids.length().to_int_wrapping()
	) {
		return
	}

	sdecl := cx.struct_decl_nodes[bi]
	smi := cx.struct_mod_ids[bi]
	if sdecl == AST_NONE or smi >= cx.mod_asts.length().to_int_wrapping() { return }

	st_tparams := cx.mod_asts[smi].type_params(sdecl)
	targs := cx.hir.structs[rsid].type_args
	var matched = false

	for k in 0..st_tparams.length().to_int_wrapping() {
		if k < targs.length().to_int_wrapping() and targs[k] == ty {
			append_param_bounds(cx.mod_asts[smi], sdecl, st_tparams[k], out)
			matched = true
		}
	}

	if not matched {
		append_param_bounds(cx.mod_asts[smi], sdecl, tname, out)
	}
}

fn append_fn_bounds(
	cx &Checker, fi Int, ty UInt32, tname &String, var out &List[String]
) Void {
	if fi < 0 or fi >= cx.fn_decl_nodes.length().to_int_wrapping() { return }

	fdecl := cx.fn_decl_nodes[fi]
	fmi := cx.body_mod_ids[fi]
	if fdecl == AST_NONE or fmi >= cx.mod_asts.length().to_int_wrapping() { return }

	ast := cx.mod_asts[fmi]
	append_param_bounds(ast, fdecl, tname, out)

	if fi < cx.fn_substs.length().to_int_wrapping() {
		subst := cx.fn_substs[fi]
		for k in subst.keys() {
			if subst[k] == ty and k != tname {
				append_param_bounds(ast, fdecl, k, out)
			}
		}
	}
}

// Collects the declared bound names (`Equal`, `Hashable`, `Clonable`, `Comparable`,
// ...) of a bounded type variable `ty` from its enclosing function, receiver type, or
// active generic instantiation.
export fn bounded_var_bounds(cx &Checker, ty UInt32) List[String] {
	var out = List[String]()
	if not is_bounded_type_var(cx, ty) { return out }

	direct := cx.bounded_var_declared_bounds.get(ty)
	if direct != null and not direct.is_empty() { return direct.clone() }

	sid := struct_idx(ty)
	tname := cx.hir.structs[sid].name.clone()

	if cx.active_fn >= 0 and cx.active_fn < cx.fn_decl_nodes.length().to_int_wrapping() {
		append_fn_bounds(cx, cx.active_fn, ty, tname, out)

		if cx.active_fn < cx.hir.funcs.length().to_int_wrapping() {
			f := cx.hir.funcs[cx.active_fn]
			if (
				not f.param_names.is_empty() and f.param_names[0] == "self"
				and not f.param_types.is_empty() and is_struct_ty(f.param_types[0])
			) {
				append_struct_bounds(cx, struct_idx(f.param_types[0]), ty, tname, out)
			}
		}

		if not out.is_empty() { return out }
	}

	// Check monomorphized functions whose substitution binds `ty` (covers calls from a
	// bounded function into a helper or stdlib method instantiated with `ty`).
	for fi in 0..cx.fn_substs.length().to_int_wrapping() {
		subst := cx.fn_substs[fi]
		for k in subst.keys() {
			if subst[k] == ty {
				append_fn_bounds(cx, fi, ty, k, out)
			}
		}
	}

	if not out.is_empty() { return out }

	// While instantiating a generic struct (resolving field types before any active
	// function is entered), find the monomorphized struct whose `type_args` hold `ty`.
	var si = cx.hir.structs.length().to_int_wrapping() - 1

	while si >= 0 {
		mst := cx.hir.structs[si]

		if mst.generic_base != null and mst.type_args.contains(ty) {
			append_struct_bounds(cx, si, ty, tname, out)
			if not out.is_empty() { return out }
		}

		si -= 1
	}

	// While instantiating a generic function signature (before `mono_fid` is recorded
	// in `cx.mono_funcs`), find the first un-instantiated template in `mi` matching
	// `cx.type_subst`.
	mi := if sid < cx.struct_mod_ids.length().to_int_wrapping() {
		cx.struct_mod_ids[sid]
	} else {
		cx.scope_mod
	}

	if mi >= 0 and mi < cx.mod_asts.length().to_int_wrapping() {
		ast := cx.mod_asts[mi]
		mono_keys := cx.mono_funcs.keys()

		for fi in 0..cx.fn_decl_nodes.length().to_int_wrapping() {
			if cx.body_mod_ids[fi] != mi { continue }

			fdecl := cx.fn_decl_nodes[fi]
			if fdecl == AST_NONE or ast.tag(fdecl) != NK_FN_DECL { continue }
			if cx.fn_substs[fi].keys().any(k => k != "Self") { continue }

			tparams := ast.type_params(fdecl)
			if tparams.length() != cx.type_subst.keys().length() { continue }
			if not tparams.all(tp => cx.type_subst.contains(tp)) { continue }

			prefix := f"{fi}__"
			if mono_keys.any(k => k.starts_with(prefix)) { continue }

			append_param_bounds(ast, fdecl, tname, out)
			if not out.is_empty() { return out }
		}
	}

	return out
}

fn bound_implies(declared, wanted &String) Bool {
	if declared == wanted { return true }
	if wanted == "Equal" and declared == "Hashable" { return true }
	if wanted == "Clonable" and (declared == "Data" or declared == "Hashable") {
		return true
	}

	return false
}

// Whether every part of `ty` is Hashable. A type under test is not: a recursive value
// has no finite hash.
fn hashable_in(var cx &Checker, ty UInt32, seen &List[UInt32]) Bool {
	if is_bound_iface(cx, ty, "Hashable") { return true }
	if is_bounded_type_var(cx, ty) {
		return bounded_var_bounds(cx, ty).any(b => bound_implies(b, "Hashable"))
	}
	if cx.is_free_type_variable(ty) or cx.iface_types.contains(ty) { return false }
	if ty == TY_FLOAT32 or ty == TY_FLOAT64 or is_fn_ty(ty) { return false }
	if is_list_ty(ty) or is_map_ty(ty) or is_set_ty(ty) { return false }
	if is_nullable_ty(ty) { return hashable_in(cx, nullable_inner(ty), seen) }
	if seen.contains(ty) { return false }
	if cx.needs_close(ty) { return false }
	if declares(cx, ty, "hash") {
		return satisfies(cx, ty, "Equal")
	}
	if declares(cx, ty, "equals") { return false }

	var parts = List[UInt32]()

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return true }

		parts = cx.hir.structs[sid].field_types.clone()
	} else if is_enum_ty(ty) {
		eid := enum_idx(ty)
		if eid < 0 or eid >= cx.hir.enums.length().to_int_wrapping() { return true }

		parts = cx.hir.enums[eid].flat_field_types.clone()
	}

	var below = seen.clone()
	below.append(ty)
	return parts.all(p => hashable_in(cx, p, below))
}

export fn hashable(var cx &Checker, ty UInt32) Bool => hashable_in(cx, ty, [])

// C's words for a type that is not Hashable.
export fn not_hashable(var cx &Checker, ty UInt32, alternative &String) String {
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
	if (
		not cx.is_free_type_variable(ty) and not cx.iface_types.contains(ty)
		and (is_struct_ty(ty) or is_enum_ty(ty))
	) {
		return f"{lead}give {shown} the methods Hashable declares, or {alternative}"
	}

	return f"{lead}{alternative}"
}

export fn cached_type_set(var cx &Checker, name &String) List[String] {
	found := cx.type_sets.get(name)
	if found != null { return found.clone() }

	members := type_set_members(cx.stdlib_sources, name)
	cx.type_sets[name.clone()] = members.clone()
	return members
}

// Whether `ty` is a member of the type set `name` (`Numeric`).
fn in_type_set(var cx &Checker, ty UInt32, name &String) Bool {
	return cached_type_set(cx, name).contains(type_show(cx.hir, ty))
}

// Whether a type has an operation of its own: `compare` for Comparable.
fn declares(var cx &Checker, ty UInt32, method &String) Bool {
	shown := declared_name(type_show(cx.hir, ty))
	return cx.fn_names().any(k => k.ends_with(f"{shown}__{method}"))
}

// Whether `ty` satisfies the bound written `bound`. A bound this does not know (an
// interface) is not decided here and counts as met.
export fn satisfies(var cx &Checker, ty UInt32, bound &String) Bool {
	if cx.has_error_ty(ty) { return true }
	if bound == "Hashable" { return hashable(cx, ty) }

	if bound == "Clonable" {
		if (
			is_bound_iface(cx, ty, "Clonable") or is_bound_iface(cx, ty, "Data")
			or is_bound_iface(cx, ty, "Hashable")
		) {
			return true
		}
		if is_bounded_type_var(cx, ty) {
			return bounded_var_bounds(cx, ty).any(b => bound_implies(b, "Clonable"))
		}
		if cx.is_free_type_variable(ty) { return false }

		return not cx.needs_close(ty)
	}

	if bound == "Data" { return data_blocker(cx, ty) == null }

	if bound == "Equal" {
		if is_bound_iface(cx, ty, "Equal") or is_bound_iface(cx, ty, "Hashable") {
			return true
		}
		if is_bounded_type_var(cx, ty) {
			return bounded_var_bounds(cx, ty).any(b => bound_implies(b, "Equal"))
		}
		if cx.is_free_type_variable(ty) or cx.iface_types.contains(ty) {
			return false
		}

		return not is_fn_ty(ty) and not holds_function(cx, ty)
	}

	ts_members := cached_type_set(cx, bound)
	if not ts_members.is_empty() {
		return ts_members.contains(type_show(cx.hir, ty))
	}

	if bound == "Comparable" {
		if is_bound_iface(cx, ty, "Comparable") { return true }
		if is_bounded_type_var(cx, ty) {
			return bounded_var_bounds(cx, ty).any(b => bound_implies(b, "Comparable"))
		}
		if cx.is_free_type_variable(ty) or cx.iface_types.contains(ty) {
			return false
		}

		return (
			is_int_type(ty) or is_float_type(ty) or ty == TY_STRING or ty == TY_BOOL
			or declares(cx, ty, "compare")
		)
	}

	return meets_interface(cx, ty, bound)
}

// Whether `ty` has every operation of the interface `bound` names by its own
// methods; a bound that names no interface, or a type whose operations are not
// listed here (a collection), counts as met.
fn meets_interface(var cx &Checker, ty UInt32, bound &String) Bool {
	iface := cx.resolve_type(bound)
	if iface == TY_ERROR or not cx.iface_types.contains(iface) { return true }
	if ty == iface { return true }

	if is_struct_ty(ty) {
		base := cx.hir.structs[struct_idx(ty)].generic_base
		if base != null and base.to_int() == struct_idx(iface) { return true }
	}

	if is_bounded_type_var(cx, ty) {
		return bounded_var_bounds(cx, ty).any(b => bound_implies(b, bound))
	}
	if cx.is_free_type_variable(ty) or cx.iface_types.contains(ty) or is_fn_ty(ty) {
		return false
	}

	known := (
		is_struct_ty(ty) or is_enum_ty(ty) or is_int_type(ty) or is_float_type(ty)
		or ty == TY_STRING or ty == TY_BOOL
	)
	if not known { return true }

	have := member_names(cx, ty)

	for fid in cx.hir.structs[struct_idx(iface)].iface_methods {
		name := cx.hir.funcs[fid.to_int()].name
		at := name.last_index_of("__") or 0
		if not have.contains(name.slice(at + 2, name.length())) { return false }
	}

	return true
}

fn holds_function(var cx &Checker, ty UInt32) Bool {
	if is_fn_ty(ty) { return true }
	if is_list_ty(ty) { return holds_function(cx, cx.list_elem(ty)) }
	if is_nullable_ty(ty) { return holds_function(cx, nullable_inner(ty)) }

	return false
}

// C's words for a type that does not meet `bound`.
export fn unsatisfied(var cx &Checker, ty UInt32, bound, alternative &String) String {
	shown := type_show(cx.hir, ty)
	ts_members := cached_type_set(cx, bound)

	if not ts_members.is_empty() {
		members := ts_members.join(", ")
		return f"{shown} is not a member of the type set {bound}; its members are {members}"
	}

	if bound == "Hashable" { return not_hashable(cx, ty, alternative) }

	if bound == "Data" {
		why := data_blocker(cx, ty)
		if why != null { return data_message(cx, ty, why) }
	}

	lead := f"{shown} does not satisfy {bound}; "

	if bound == "Clonable" and not cx.is_free_type_variable(ty) {
		what := if cx.needs_close(ty) {
			"a Closeable resource, which has one owner and closes once"
		} else if holds_function(cx, ty) {
			"a function value, which owns its captures and has one owner"
		} else {
			"a native value without a `clone` of its own, which has one owner"
		}
		return f"{lead}it is or holds {what}, so it cannot be cloned; move it, or use it in place"
	}

	if (
		not cx.is_free_type_variable(ty) and not cx.iface_types.contains(ty)
		and (is_struct_ty(ty) or is_enum_ty(ty))
	) {
		return f"{lead}give {shown} the methods {bound} declares, or {alternative}"
	}

	return f"{lead}{alternative}"
}

// The reason a method of the standard library does not apply to `recv`, when the
// element it holds fails the bound the method declares: "sum requires String to be
// Numeric[...]; ...". Null when the method applies or declares no bound.
export fn unmet_member_bound(
	var cx &Checker, recv UInt32, member &String, argc Int
) String? {
	if is_struct_ty(recv) {
		sid := struct_idx(recv)

		if sid < cx.hir.structs.length().to_int_wrapping() {
			base_id := cx.hir.structs[sid].generic_base
			targs := cx.hir.structs[sid].type_args.clone()

			if base_id != null and not targs.is_empty() {
				base_ty := (
					cx.hir.structs[base_id.to_int()].id
					+ (recv - (sid.to_uint32() or 0))
				)
				fid := cx.lookup_method_fn(base_ty, member)

				if fid != null {
					fi := fid.to_int()

					if (
						fi < cx.fn_decl_nodes.length().to_int_wrapping()
						and fi < cx.body_mod_ids.length().to_int_wrapping()
					) {
						decl := cx.fn_decl_nodes[fi]
						mi := cx.body_mod_ids[fi]

						if (
							decl != AST_NONE
							and mi < cx.mod_asts.length().to_int_wrapping()
						) {
							var b_idxs = List[Int]()
							var b_names = List[String]()
							infos := cx.mod_asts[mi].type_param_info(decl)

							for ti in 0..infos.length().to_int_wrapping() {
								if ti >= targs.length().to_int_wrapping() { break }

								for bnode in infos[ti].bounds {
									b_idxs.append(ti)
									b_names.append(
										cx.mod_asts[
											mi
										].strings.get(
											cx.mod_asts[
												mi
											].lhs(bnode)
										).clone()
									)
								}
							}

							for bi in 0..b_idxs.length().to_int_wrapping() {
								elem := targs[b_idxs[bi]]
								bname := b_names[bi].clone()

								if not satisfies(cx, elem, bname) {
									shown := type_show(cx.hir, elem)
									wanted := if bname == "Numeric" {
										f"Numeric[{cached_type_set(cx, "Numeric").join(", ")}]"
									} else {
										bname.clone()
									}
									if cx.is_free_type_variable(elem) {
										return f"; {member} requires {shown} to be {wanted}; declare {shown} {wanted} on the enclosing function"
									}

									return f"; {member} requires {shown} to be {wanted}; {unsatisfied(cx, elem, bname, "use a type that implements it")}"
								}
							}
						}
					}
				}
			}
		}

		return null
	}

	if not is_list_ty(recv) { return null }

	if not cx.member_bounds_read {
		cx.member_bounds = receiver_bounds(cx.stdlib_sources)
		cx.member_bounds_read = true
	}

	found := cx.member_bounds.get(f"List.{member}/{argc}")
	if found == null { return null }

	bound := found.clone()
	elem := cx.list_elem(recv)
	if satisfies(cx, elem, bound) { return null }

	shown := type_show(cx.hir, elem)
	wanted := if bound == "Numeric" {
		f"Numeric[{cached_type_set(cx, "Numeric").join(", ")}]"
	} else {
		bound.clone()
	}
	if cx.is_free_type_variable(elem) {
		return f"; {member} requires {shown} to be {wanted}; declare {shown} {wanted} on the enclosing function"
	}

	return f"; {member} requires {shown} to be {wanted}; {unsatisfied(cx, elem, bound, "use a type that implements it")}"
}

// Whether `c` can be part of a written name.
fn is_word_char(c &String) Bool {
	return (
		(c >= "a" and c <= "z") or (c >= "A" and c <= "Z") or (c >= "0" and c <= "9")
		or c == "_"
	)
}

// `text` with the name `word` replaced by `with` wherever it stands alone.
fn substitute_word(text, word, with &String) String {
	var out = ""
	var i = 0
	n := text.length()
	w := word.length()

	while i < n.to_int_wrapping() {
		before := if i == 0 {
			""
		} else {
			text.slice((i - 1).to_uint64_wrapping(), i.to_uint64_wrapping())
		}
		after := if i + w.to_int_wrapping() >= n.to_int_wrapping() {
			""
		} else {
			text.slice(
				(i + w.to_int_wrapping()).to_uint64_wrapping(),
				(i + w.to_int_wrapping() + 1).to_uint64_wrapping()
			)
		}
		hit := (
			i + w.to_int_wrapping() <= n.to_int_wrapping()
			and text.slice(
				i.to_uint64_wrapping(), (i + w.to_int_wrapping()).to_uint64_wrapping()
			) == word
			and not is_word_char(before)
			and not is_word_char(after)
		)

		if hit {
			out += with
			i += w.to_int_wrapping()
		} else {
			out += text.slice(i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping())
			i += 1
		}
	}

	return out
}

// When `member` called with `argc` arguments fails the bound of its list element but
// the library also has a form that takes one more, the parameter that form needs:
// `sort()` on a list of a type with no `compare` is missing `compare`. The name and the
// type shown for this list, tab separated; null otherwise.
export fn missing_member_parameter(
	var cx &Checker, recv UInt32, member &String, argc Int
) String? {
	if unmet_member_bound(cx, recv, member, argc) == null { return null }

	if not cx.member_params_read {
		cx.member_params = receiver_first_params(cx.stdlib_sources)
		cx.member_params_read = true
	}

	found := cx.member_params.get(f"List.{member}/{argc + 1}")
	if found == null { return null }

	parts := found.split("\t")
	shown := substitute_word(parts[1], parts[2], type_show(cx.hir, cx.list_elem(recv)))
	return f"{parts[0]}\t{shown}"
}

// Why `clone` does not apply to a value of type `ty`, as the text that follows the
// unknown-member message: "" for a type that is itself or holds a resource (it simply
// has no `clone`), the bound sentence for an optional, which borrows `clone` from its
// payload. Null when `ty` can be cloned.
export fn unmet_clone(var cx &Checker, ty UInt32) String? {
	if is_nullable_ty(ty) {
		inner := nullable_inner(ty)
		if satisfies(cx, inner, "Clonable") { return null }

		shown := type_show(cx.hir, inner)
		return f"; clone requires {shown} to be Clonable; {unsatisfied(cx, inner, "Clonable", "use a type that implements it")}"
	}

	if satisfies(cx, ty, "Clonable") { return null }

	if is_bounded_type_var(cx, ty) {
		shown := type_show(cx.hir, ty)
		bounds := bounded_var_bounds(cx, ty)
		if not bounds.is_empty() {
			return f"; no bound of {shown} declares it: add `Clonable` to its bounds, as in `[{shown} {bounds.join(" & ")} & Clonable]`, or call it on a concrete type"
		}
	}

	return ""
}

// Reports the first type argument of the call at `span` that fails the bound its type
// parameter declares (`fn twice[T Clonable]` called with a resource), and answers
// whether one did.
export fn report_unmet_type_bounds(
	var cx &Checker, callee_ast &Ast, infos &List[TypeParamInfo], targs &List[UInt32],
	span Span
) Bool {
	for k in 0..infos.length().to_int_wrapping() {
		if k >= targs.length().to_int_wrapping() or targs[k] == TY_ERROR { continue }

		for node in infos[k].bounds {
			bound := callee_ast.strings.get(callee_ast.lhs(node)).clone()
			if satisfies(cx, targs[k], bound) { continue }

			code := if bound == "Hashable" { "MS3021" } else { "MS3000" }
			cx.report(
				span,
				code,
				unsatisfied(
					cx, targs[k], bound, "pass a type that already implements it"
				),
			)
			return true
		}
	}

	return false
}

// Whether `name` is a primitive or reserved intrinsic interface that cannot be used as
// a type parameter name (C: `check/typevars.c`).
export fn is_intrinsic_type_param(name &String) Bool {
	return (
		name == "Int" or name == "Int8" or name == "Int16" or name == "Int32"
		or name == "Int64" or name == "UInt8" or name == "UInt16" or name == "UInt32"
		or name == "UInt64" or name == "UInt" or name == "Float" or name == "Float32" or name == "Float64"
		or name == "Bool" or name == "String" or name == "Bytes" or name == "Void"
		or name == "Never" or name == "Null" or name == "Equal" or name == "Comparable"
		or name == "Hashable" or name == "Clonable"
	)
}

// Finds the byte span of the `target_index`-th type parameter named `name` inside the
// `[...]` list following `after` in `source`.
export fn type_param_span(
	source &String, after, file UInt32, target_index Int, name &String
) Span {
	bytes := source.view_bytes()
	n := bytes.length()
	var i = after.to_int()
	while i < n.to_int_wrapping() and bytes.get(i.to_uint64_wrapping()) != 91 { i += 1 }
	if i >= n.to_int_wrapping() { return Span(file, after, after) }

	i += 1

	var depth = 0
	var idx = 0
	var at_param_start = true

	while i < n.to_int_wrapping() {
		c := bytes.get(i.to_uint64_wrapping())
		if c == 93 and depth == 0 { break }

		if c == 91 {
			depth += 1
			i += 1
			continue
		}

		if c == 93 {
			depth -= 1
			i += 1
			continue
		}

		if c == 44 and depth == 0 {
			idx += 1
			at_param_start = true
			i += 1
			continue
		}

		if at_param_start and depth == 0 and c != 32 and c != 9 and c != 10 and c != 13 {
			if idx == target_index {
				start := i.to_uint32() or 0
				end := (i + name.length().to_int_wrapping()).to_uint32() or start
				return Span(file, start, end)
			}

			at_param_start = false
		}

		i += 1
	}

	return Span(file, after, after)
}

// Reports a user interface declared with zero operations (`interface Marker { ... }`).
export fn check_empty_interface(var cx &Checker, ast &Ast, decl UInt32) Void {
	ex := ast.rhs(decl).to_int()
	if ex + 1 >= ast.extra.length().to_int_wrapping() { return }
	if ast.extra[ex + 1] != 0 { return }

	cx.report(
		ast.span(decl).clone(),
		"MS3000",
		"an interface declares at least one operation; only the standard library declares a property without operations, like `Data`",
	)
}

// Reports when a type parameter's default type argument (`[T Named = Int]`) does not
// satisfy one of its bounds.
export fn check_default_type_arg_bounds(
	var cx &Checker, ast &Ast, info &TypeParamInfo, def_ty UInt32
) Void {
	if def_ty == TY_ERROR or cx.has_error_ty(def_ty) { return }

	for bound_node in info.bounds {
		if ast.lhs(bound_node) == 0 { continue }

		bound := ast.strings.get(ast.lhs(bound_node)).clone()
		if satisfies(cx, def_ty, bound) { continue }

		code := if bound == "Hashable" { "MS3021" } else { "MS3000" }
		cx.report(
			ast.span(info.default).clone(),
			code,
			unsatisfied(
				cx, def_ty, bound, "choose a default that already implements it"
			),
		)
	}
}

// Reports each type argument of an applied generic type (`MapEntry[List[Int], Int]`)
// that fails a bound declared on its target type parameter.
export fn report_unmet_type_arg_bounds(
	var cx &Checker, target_ast &Ast, infos &List[TypeParamInfo], targs &List[UInt32],
	arg_spans &List[Span]
) Void {
	for k in 0..infos.length().to_int_wrapping() {
		if (
			k >= targs.length().to_int_wrapping()
			or k >= arg_spans.length().to_int_wrapping()
		) {
			break
		}
		if targs[k] == TY_ERROR or cx.has_error_ty(targs[k]) { continue }

		for node in infos[k].bounds {
			if target_ast.lhs(node) == 0 { continue }

			bound := target_ast.strings.get(target_ast.lhs(node)).clone()
			if satisfies(cx, targs[k], bound) { continue }

			code := if bound == "Hashable" { "MS3021" } else { "MS3000" }
			cx.report(
				arg_spans[k].clone(), code,
				unsatisfied(cx, targs[k], bound, "use a type that implements it")
			)
		}
	}
}
