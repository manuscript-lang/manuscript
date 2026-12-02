// MSL106: a capitalized match arm payload binding makes a fresh local, so
// `Circle(Shape)` does not match a case named `Shape` (src/tooling/lint_matches.c).
import (
	LintFinding, lint_finding from "./lint_finding.ms",
	Scan, name_of, start_of from "./lint_scan.ms",
	TypeIndex from "./lint_types.ms",
	NK_CALL_EXPR,
	NK_ENUM_DECL,
	NK_IDENT,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_MEMBER,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
)

// The type names written or imported by the module, then the case names of its enums.
fn visible_names(scan Scan, index TypeIndex) Set[String] {
	ast := scan.ast
	var types = Set[String]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_IMPORT_DECL {
			at := ast.lhs(decl).to_int()
			var i = at + 1

			for group in 0..ast.extra[at].to_int() {
				count := ast.extra[i + 1].to_int()

				for pair in 0..count {
					orig := name_of(scan, ast.extra[i + 2 + pair * 2])
					alias := name_of(scan, ast.extra[i + 3 + pair * 2])
					if index.type_names.contains(
						orig
					) { types.add(alias) }
				}

				i += 2 + 2 * count
			}
		}

		if (
			tag == NK_TYPE_DECL
			or tag == NK_ENUM_DECL
			or tag == NK_INTERFACE_DECL
			or tag == NK_TYPE_ALIAS
		) { types.add(name_of(scan, ast.lhs(decl))) }
	}

	var names = types.clone()
	for ty in types {
		for name in index.cases.get(ty) or [] { names.add(name.clone()) }
	}
	return names
}

// The final written segment of an arm pattern's name: `ok` for `Result.ok(v)`.
fn arm_name(scan Scan, pattern UInt32) String {
	ast := scan.ast
	callee := ast.lhs(pattern)
	if ast.tag(callee) == NK_MEMBER { return name_of(scan, ast.rhs(callee)) }
	if ast.tag(callee) == NK_IDENT { return name_of(scan, ast.lhs(callee)) }

	return ""
}

// Whether payload `slot` of arm `arm` of an `ty` scrutinee is a type with a case
// `name`.
fn payload_has_case(index TypeIndex, ty, arm, name String, slot Int) Bool {
	if (ty.ends_with("!") and arm == "ok") or (ty.ends_with("?") and arm == "some") {
		inner := ty.slice(0, ty.length() - 1)
		return slot == 0 and (index.cases.get(inner) or []).contains(name)
	}

	own := index.cases.get(ty) or []
	if own.contains(name) { return true }

	at := own.index_of(arm) or -1
	if at < 0 { return false }

	fields := (index.payloads.get(ty) or [])[at]
	return (
		slot < fields.length()
		and (index.cases.get(fields[slot]) or []).contains(name)
	)
}

// Every capitalized binding of match `id` whose name is a type or a case.
export fn shadowed_payloads(
	scan Scan,
	index TypeIndex,
	id UInt32,
	scrutinee String,
	var findings List[LintFinding],
) Void {
	ast := scan.ast
	at := ast.rhs(id).to_int()
	visible := visible_names(scan, index)

	for arm in 0..ast.extra[at].to_int() {
		pattern := ast.extra[at + 1 + arm * 2]
		if ast.tag(pattern) != NK_CALL_EXPR { continue }

		written := arm_name(scan, pattern)
		subs := ast.rhs(pattern).to_int()

		for slot in 0..ast.extra[subs].to_int() {
			binding := ast.extra[subs + 1 + slot]
			if ast.tag(
				binding
			) != NK_IDENT or ast.lhs(binding) == 0 { continue }

			name := name_of(scan, ast.lhs(binding))
			first := name.to_bytes()[0]
			if first < 65 or first > 90 { continue }
			if (
				not visible.contains(name)
				and not payload_has_case(
					index,
					scrutinee,
					written,
					name,
					slot,
				)
			) { continue }

			findings.append(
				lint_finding(
					"MSL106",
					start_of(scan, binding),
					f"Match arm binding '{name}' creates a fresh binding instead of matching a type or case; rename it to a lowercase name, or match the case in a helper",
				)
			)
		}
	}
}
