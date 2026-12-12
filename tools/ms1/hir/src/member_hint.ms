// MS2001 for a member a type does not have: the list of names it does have, and the
// hints C gives first (a habit from another language, an unwrapped payload, a
// synonym or a near name). Port of src/compiler/check/members.c.
import (
	Checker from "./check_state.ms",
	declared_methods, intrinsic_members from "./intrinsic_members.ms",
	emit_point_resolution from "./resolve_diag.ms",
	suggest_closest, suggest_list from "./suggest.ms",
	declared_name, type_show from "./type_show.ms",
	TY_BOOL,
	TY_BYTES,
	TY_BYTES_BUILDER,
	TY_ERROR,
	TY_INT,
	TY_STRING,
	TY_VOID,
	enum_idx,
	is_enum_ty,
	is_float_type,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	make_nullable_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// The functions the prelude and the module declare on the type named `head`.
fn declared_on(cx &Checker, head &String) List[String] {
	var out = List[String]()
	prefix := f"{head}__"
	for fk in cx.fn_names() {
		if fk.starts_with(prefix) {
			out.append(fk.slice(prefix.length(), fk.length()))
		}
	}
	return out
}

// The names a value of type `ty` has: fields, then the operations declared for it.
export fn member_names(cx &Checker, ty UInt32) List[String] {
	var names = List[String]()

	if is_struct_ty(ty) {
		idx := struct_idx(ty)

		if idx >= 0 and idx < cx.hir.structs.length().to_int_wrapping() {
			st := cx.hir.structs[idx]
			names.extend(st.field_names.clone())
			names.extend(declared_on(cx, st.name))

			for fid in st.iface_methods {
				full := cx.hir.funcs[fid.to_int()].name
				at := full.last_index_of("__")
				var mname = full.clone()
				if at != null {
					mname = full.slice(at + 2, full.length())
				}
				if not names.contains(mname) {
					names.append(mname)
				}
			}

			bounds := cx.bounded_var_declared_bounds.get(ty)
			if bounds != null {
				for bname in bounds {
					if cx.type_sets.contains(bname) {
						for m in declared_on(cx, bname) {
							if not names.contains(m) {
								names.append(m.clone())
							}
						}
					}
				}
			}
		}
	} else if is_enum_ty(ty) {
		idx := enum_idx(ty)
		if idx >= 0 and idx < cx.hir.enums.length().to_int_wrapping() {
			names.extend(declared_on(cx, cx.hir.enums[idx].name))
		}
	} else if is_int_type(ty) or is_float_type(ty) or ty == TY_STRING {
		head := type_show(cx.hir, ty)
		names.extend(intrinsic_members(cx.stdlib_sources, head))
		names.extend(declared_on(cx, head))

		// A primitive is copied, so it has no `clone`; every number and a String have
		// `to_string` as a conversion C does not list.
		names = names.filter(n => n != "clone" and n != "to_string")
	} else if ty == TY_BOOL {
		names.extend(["compare", "to_string"])
	} else if ty == TY_BYTES {
		names.extend(["decode_utf8", "get", "is_empty", "length", "slice", "to_string"])
	} else if ty == TY_BYTES_BUILDER {
		names.extend(declared_on(cx, "BytesBuilder"))
	} else if is_list_ty(ty) {
		names.extend(declared_on(cx, "List"))
	} else if is_map_ty(ty) {
		names.extend(declared_on(cx, "Map"))
	} else if is_set_ty(ty) {
		names.extend(declared_on(cx, "Set"))
	} else if is_result_ty(ty) {
		names.extend(declared_methods(cx.stdlib_sources, "Result"))
	} else if is_nullable_ty(ty) {
		names.extend(declared_methods(cx.stdlib_sources, "Nullable"))
	}

	return names
}

// C's wording for the member list: everything up to 40 names, otherwise the names
// sharing the written name's first letter and the total count.
fn available_members(names &List[String], member &String) String {
	total := names.distinct().length()
	all := f"; available: {suggest_list(names, 40)}"
	if total <= 40 { return all }

	first := member.slice(0, 1)
	same := names.filter(n => n.starts_with(first))
	if same.is_empty() { return all }

	return f"; available starting with '{first}': {suggest_list(same, (same.length() + 1).to_int_wrapping())}; {total} members in total"
}

// The hint for an optional or result whose payload has the member: unwrap it first.
fn payload_hint(cx &Checker, ty UInt32, member &String, on_field Bool) String? {
	optional := is_nullable_ty(ty)
	if not optional and not is_result_ty(ty) { return null }

	payload := if optional {
		nullable_inner(ty)
	} else {
		cx.result_ok(ty)
	}
	if not member_names(cx, payload).contains(member) { return null }

	kind := if optional { "a nullable" } else { "a Result" }
	head := f"; the value is {kind} of {type_show(cx.hir, payload)}, which has {member}"
	if optional and on_field {
		return f"{head}: a field is not narrowed by a null test, so bind it to a name first, as in `x := a.b` then `if x != null \{ x.{member} \}`, or write `x or default`"
	}

	unwrap := if optional {
		"`if x != null { ... }` or `x or default`"
	} else {
		"`x?` inside a fn that returns Result, `if value := x { ... }` or x.get_or(default)"
	}
	return f"{head}: unwrap it first with {unwrap}"
}

// Habits from other languages, in the order C tries them: a name the module declares
// as a function, an optional or result read as in other languages, `is_none` on a
// value that cannot be none.
fn habit_before_payload(cx &Checker, ty UInt32, member &String) String? {
	if cx.fn_id(member) != null {
		shown := type_show(cx.hir, ty)
		return f"; {member} is a function here, not a method of {shown}: call it as {member}(value) with the value as an argument, or declare it as a method with `fn {shown}.{member}()`"
	}

	optional := is_nullable_ty(ty)
	result := is_result_ty(ty)
	var fix = ""

	if (
		optional
		and [
			"unwrap", "expect", "value", "unwrap_or", "unwrap_or_else", "or_default",
			"unwrap_or_default"
		].contains(member)
	) {
		fix = "read a nullable with `x or default` or `if x != null { ... }`"
	} else if (
		optional and ["map_or", "is_some_and", "flatten", "filter"].contains(member)
	) {
		fix = "test a nullable with `if x != null { ... }` or give it a default with `x or default`"
	} else if (
		result
		and [
			"unwrap", "expect", "unwrap_or", "unwrap_or_else", "unwrap_or_default"
		].contains(member)
	) {
		fix = "read a Result with `x?` inside a fn that returns Result, x.get_or(default), x.get_or_else(create) for a lazy fallback, or `if value := x { ... }`"
	} else if result and ["unwrap_err", "err", "ok"].contains(member) {
		fix = "inspect a Result with `if value := x { ... }` or is_error()"
	}

	if not fix.is_empty() { return f"; {fix}" }
	if not optional and not result and (member == "is_none" or member == "is_some") {
		return f"; a value of type {type_show(cx.hir, ty)} is never null here. xs[i] returns the element and faults when i is out of range: use xs.get_or(i, default) for a fallback, or check i against xs.length() first"
	}

	return null
}

// The names a habit from another language maps to, as C's MEMBER_SYNONYMS lists them.
fn synonyms_of(member &String) List[String] {
	if member == "byte_length" { return ["length"] }
	if member == "len" or member == "size" or member == "count" {
		return ["length", "scalar_length"]
	}
	if member == "length" { return ["scalar_length"] }
	if member == "push" or member == "insert" { return ["append", "add"] }
	if member == "add" { return ["append"] }
	if member == "delete" { return ["remove"] }
	if member == "decode" or member == "toString" or member == "to_text" {
		return ["to_string"]
	}
	if member == "includes" or member == "has" { return ["contains"] }
	if member == "indexOf" or member == "find_index" { return ["index_of"] }
	if member == "reduce" { return ["fold"] }
	if member == "each" { return ["for_each"] }
	if member == "substring" or member == "substr" { return ["slice", "view"] }
	if member == "charAt" or member == "char_at" { return ["scalar_at"] }
	if member == "sort" { return ["sorted"] }
	if member == "trim_left" or member == "trimStart" { return ["trim_start"] }
	if member == "trim_right" or member == "trimEnd" { return ["trim_end"] }
	if member == "to_upper" or member == "to_uppercase" or member == "toUpperCase" {
		return ["upper"]
	}
	if member == "to_lower" or member == "to_lowercase" or member == "toLowerCase" {
		return ["lower"]
	}
	if member == "to_int" { return ["parse_int", "truncate_to_int"] }
	if member == "replace_all" { return ["replace"] }
	if member == "replace_n" { return ["replace", "replace_first"] }

	return []
}

// `toUpper` as `to_upper`.
fn snake_case(name &String) String {
	var out = ""

	for i in 0..name.length().to_int_wrapping() {
		c := name.slice(i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping())
		lower := c.lower()
		out = if c == lower { f"{out}{c}" } else { f"{out}_{lower}" }
	}

	return out
}

// `; did you mean 'a' or 'b'?` for the snake_case spelling of the name or a synonym
// the type has.
fn synonym_hint(member &String, names &List[String]) String? {
	var found = List[String]()
	snake := snake_case(member)
	if snake != member and names.contains(snake) { found.append(snake) }
	for alternative in synonyms_of(member) {
		if names.contains(alternative) {
			found.append(alternative)
		}
	}
	if found.is_empty() { return null }

	quoted := found.map(n => "'" + n + "'")
	return f"; did you mean {quoted.join(" or ")}?"
}

// The renames and habits that follow the payload hint: `some`/`every`, `Map.set`, then
// synonyms.
fn habit_after_payload(
	cx &Checker, ty UInt32, member &String, names &List[String]
) String? {
	collection := is_list_ty(ty) or is_map_ty(ty) or is_set_ty(ty)

	if collection and (member == "some" or member == "every") {
		now := if member == "some" { "any" } else { "all" }
		return f"; {member}(predicate) is now {now}(predicate)"
	}

	if is_list_ty(ty) and member == "get" {
		return "; a List has no `get`, write xs[i] (negative indexes count from the end and an index out of range faults), or xs.get_or(i, default) for a fallback"
	}
	if is_map_ty(ty) and member == "set" {
		return f"; write m[key] = value or m.add(key, value) to insert or replace a Map entry; available: {suggest_list(names, names.length().to_int_wrapping())}"
	}

	return synonym_hint(member, names)
}

// MS2001 for `member`, which a value of type `ty` does not have. `on_field` is true
// when the receiver is itself a field access (a nullable field is not narrowed).
// The interface in scope that declares a method called `member`, which a bound could
// name. An interface hidden by the type variable's own name (`Box[Named Named]`) is
// skipped so the hint falls back to `Contract`.
fn prelude_interface_for(member &String) String? {
	if member == "clone" { return "Clonable" }
	if member == "equals" { return "Equal" }
	if member == "compare" { return "Comparable" }
	if member == "hash" { return "Hashable" }
	if member == "to_string" { return "Stringable" }
	if member == "close" { return "Closeable" }
	if member == "write" { return "Writable" }
	if member == "next" { return "Iterator" }

	return null
}

fn declaring_interface(cx &Checker, shown, member &String) String? {
	for sid in 0..cx.hir.structs.length().to_int_wrapping() {
		st := cx.hir.structs[sid]
		if not st.is_iface or cx.struct_decl_nodes[sid] == AST_NONE { continue }

		dname := declared_name(st.name)
		if dname == shown { continue }

		in_scope := cx.struct_id(dname)
		if in_scope == null or in_scope.to_int() != sid { continue }

		for fid in st.iface_methods {
			full := cx.hir.funcs[fid.to_int()].name
			if full == member or full.ends_with(f"__{member}") {
				return dname
			}
		}
	}

	prelude := prelude_interface_for(member)
	if prelude != null and prelude != shown { return prelude }

	return null
}

fn is_bounded_type_variable(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) or cx.is_free_type_variable(ty) { return false }

	sid := struct_idx(ty)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return false }

	st := cx.hir.structs[sid]
	return (
		st.is_iface and not st.unbounded
		and sid < cx.struct_decl_nodes.length().to_int_wrapping()
		and cx.struct_decl_nodes[sid] == AST_NONE
	)
}

// What to say of a member on a type parameter with no bound.
fn free_variable_hint(cx &Checker, shown, member &String) String {
	named := declaring_interface(cx, shown, member) or "Contract"
	return f"; {shown} has no bound, so it has no operations: bound it where it is declared, as in `fn f[{shown} {named}]` for a function or `fn var Repository[{shown} {named}].add` for a method of a generic type"
}

// The rewrite for a method a nullable once had, or null when it never had one.
fn removed_nullable_write(member &String) String? {
	if member == "map" or member == "and_then" or member == "ok_or_else" {
		return "if x != null { ... }` and use `x"
	}
	if member == "get" {
		return "if x != null { ... }` and use `x`, `x or d` for a fallback, or `x or panic(\"...\")"
	}
	if member == "ok_or" { return "ok_or(x, cause)" }
	if member == "is_none" { return "x == null" }
	if member == "is_some" { return "x != null" }
	if member == "get_or" { return "x or d" }
	if member == "get_or_else" or member == "or_else" { return "x or compute()" }

	return null
}

// Whether `ty` is the abstract `Self` of a method declared on a type set, and every
// member of the set has a field or method `member`. Each member's own copy of the
// method is checked with its real type, so the abstract check leaves such a use to it.
export fn set_members_all_have(var cx &Checker, ty UInt32, member &String) Bool {
	bounds := cx.bounded_var_declared_bounds.get(ty)
	if bounds == null or bounds.is_empty() { return false }

	var queue = [bounds[0].clone()]
	var seen = Set[String]()
	var leaves = List[String]()

	while not queue.is_empty() {
		cur := queue.pop() or ""
		if seen.contains(cur) { continue }

		seen.add(cur.clone())

		sub := cx.type_sets.get(cur)

		if sub != null {
			queue.extend(sub.clone())
		} else {
			leaves.append(cur)
		}
	}

	if leaves.is_empty() or not cx.type_sets.contains(bounds[0]) { return false }

	for leaf in leaves {
		mty := cx.resolve_type(leaf)
		if mty == TY_ERROR or not is_struct_ty(mty) { return false }

		st := cx.hir.structs[struct_idx(mty)]
		has_field := st.field_names.contains(member)
		has_method := cx.method_fns.contains(f"{st.name}__{member}")
		if not has_field and not has_method { return false }
	}

	return true
}

export fn report_unknown_member(
	var cx &Checker, span Span, ty UInt32, member &String, on_field Bool = false,
	unmet &String = ""
) Void {
	if cx.has_error_ty(ty) { return }
	if set_members_all_have(cx, ty, member) { return }

	removed := if is_nullable_ty(ty) { removed_nullable_write(member) } else { null }

	if removed != null {
		cx.report(
			span, "MS3000", f"a nullable has no method `{member}`; write `{removed}`"
		)
		return
	}

	names := member_names(cx, ty)
	var hint = ""
	before := habit_before_payload(cx, ty, member)
	payload := if before == null { payload_hint(cx, ty, member, on_field) } else { null }
	after := if before == null and payload == null {
		habit_after_payload(cx, ty, member, names)
	} else {
		null
	}

	if not unmet.is_empty() {
		hint = unmet.clone()
	} else if before != null {
		hint = before
	} else if payload != null {
		hint = payload
	} else if after != null {
		hint = after
	} else {
		near := suggest_closest(member, names)

		if near != null {
			hint = f"; did you mean '{near}'?"
			if names.distinct().length() <= 40 {
				hint = f"{hint}{available_members(names, member)}"
			}
		} else if not names.is_empty() and ty != TY_VOID {
			hint = available_members(names, member)
		} else if cx.is_free_type_variable(ty) {
			hint = free_variable_hint(cx, type_show(cx.hir, ty), member)
		} else if is_bounded_type_variable(cx, ty) {
			shown := type_show(cx.hir, ty)
			hint = f"; no bound of {shown} declares it: add an interface that does to its bounds, or call it on a concrete type"
		} else {
			hint = "; this type has no fields or operations"
		}
	}

	// An operation that returns its Result directly has nothing to wait for.
	waits := is_result_ty(ty) and member == "wait"
	if waits {
		hint = f"{hint}; this call returns its Result directly, not a Promise, so drop `.wait()`"
	}

	source := if span.file.to_int() < cx.sources.length().to_int_wrapping() {
		cx.sources[span.file.to_int()].clone()
	} else {
		""
	}
	after_name := span.start.to_int() + member.length().to_int_wrapping()
	bare_call := (
		waits
		and span.start > 0
		and after_name + 2 <= source.length().to_int_wrapping()
		and source.slice(
			after_name.to_uint64_wrapping(), (after_name + 2).to_uint64_wrapping()
		) == "()"
	)
	emit_point_resolution(
		cx,
		span.file,
		span.start,
		"MS2001",
		f"unknown or ambiguous member {member} on {type_show(cx.hir, ty)}{hint}",
		bare_call,
		if bare_call {
			Span(span.file, span.start - 1, (after_name + 2).to_uint32() or 0)
		} else {
			Span(0, 0, 0)
		},
		"",
	)
}

// MS2001 for `Type.case` (`call` false) or `Type.case(...)` where the enum has no such
// case: its cases are listed, and a bare name adds that a payload case needs the call.
export fn report_unknown_case(
	var cx &Checker, span Span, enum_name, case_name &String, cases &List[String],
	call Bool
) Void {
	kind := if call { "unknown alternative case" } else { "unknown or non-nullary alternative case" }
	tail := if call { "" } else { " (cases with payloads need call syntax)" }
	emit_point_resolution(
		cx, span.file, span.start, "MS2001",
		f"{kind} {case_name} of {enum_name}; cases: {suggest_list(cases, 12)}{tail}",
		false, Span(0, 0, 0), ""
	)
}

// The type a name stands for when it is written before `.member` and nothing else of
// that name is in scope (no local, constant or function): the name of a type is not a
// value, so what follows it can only be an enum case.
export fn type_named_before_member(var cx &Checker, name &String) UInt32? {
	if cx.locals.get(name) != null { return null }
	if cx.fn_id(name) != null { return null }
	if cx.scopes[cx.scope_mod].consts.get(name) != null { return null }
	if cx.scopes[cx.scope_mod].const_exprs.get(name) != null { return null }
	if name == "Nullable" { return make_nullable_ty(TY_INT) }

	owner := cx.resolve_type(name)
	return if owner == TY_ERROR { null } else { owner }
}

// MS2001 for `Type.member` (`call` false) or `Type.member(...)` where `Type` is not an
// enum with that case: a type with no cases has no static members, an interface or
// nullable is not an alternative, and any other type is followed only by a case.
export fn report_type_member(
	var cx &Checker, span Span, owner UInt32, name, member &String, call Bool
) Void {
	primitive := (
		is_int_type(owner) or is_float_type(owner) or owner == TY_STRING
		or owner == TY_BOOL
	)
	has_cases := is_enum_ty(owner)
	var text = ""

	if name == "Nullable" {
		text = "Nullable has no qualified cases; write null or the plain value where a T? is expected, and put the type on the binding, e.g. x Int? := null"
	} else if cx.iface_types.contains(owner) {
		text = f"{name} is an interface, not an alternative; declare a concrete type with the methods {name} lists, then construct that concrete type"
	} else if primitive or (call and not has_cases) {
		shape := if call { f"{name}.{member}(...)" } else { f"{name}.{member}" }
		text = f"{name} has no cases or static members, so `{shape}` does not exist; if {member} is a module function, import it and call {member}(...); if it is a method, call it on a value"
	} else if call {
		return
	} else {
		text = f"{name} has no member {member}; a type name is followed only by an enum case"
	}

	emit_point_resolution(
		cx, span.file, span.start, "MS2001", text, false, Span(0, 0, 0), ""
	)
}

// MS2001 for an arm that names a lowercase binding where the matched enum has no such
// case: only a nullable's arm binds its payload with a lone name.
export fn report_binding_not_a_case(
	var cx &Checker, span Span, name, enum_name &String, cases &List[String]
) Void {
	emit_point_resolution(
		cx,
		span.file,
		span.start,
		"MS2001",
		f"'{name}' is not a case of {enum_name}; a lone lowercase name binds a nullable's payload, but this is not a nullable; use '_' for a catch-all arm, or one of the cases: {suggest_list(cases, 12)}",
		false,
		Span(0, 0, 0),
		"",
	)
}

// MS2001 for an arm over a nullable that names a case it does not have (`Some(v)`,
// `None`); a close name is suggested.
export fn report_unknown_optional_case(var cx &Checker, span Span, name &String) Void {
	close := suggest_closest(name, ["null", "some"])
	hint := if close == null { "" } else { f"; did you mean '{close or ""}'?" }
	emit_point_resolution(
		cx, span.file, span.start, "MS2001",
		f"unknown case {name} of Nullable; cases: null, some{hint}", false,
		Span(0, 0, 0), ""
	)
}

// MS2001 for a literal arm over a nullable.
export fn report_optional_literal_arm(var cx &Checker, span Span) Void {
	emit_point_resolution(
		cx,
		span.file,
		span.start,
		"MS2001",
		"a literal pattern cannot match Nullable; literals match only Int, String or Bool, so match one of the cases: null, some",
		false,
		Span(0, 0, 0),
		"",
	)
}
