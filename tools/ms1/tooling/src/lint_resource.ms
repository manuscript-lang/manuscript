// MSL114: a resource whose `close()` ends it at scope end but which also has a
// `flush()` or `commit()` that nothing calls first (src/tooling/lint_calls.c).
import (
	LintFinding, lint_finding from "./lint_finding.ms",
	Scan, name_of, start_of from "./lint_scan.ms",
	TypeMeta, type_of_node from "./lint_types.ms",
	children from "./lint_walk.ms",
	HirModule from "@hir/hir.ms",
	NK_ASSIGN,
	NK_CALL_EXPR,
	NK_IDENT,
	NK_LAMBDA,
	NK_LET,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_RETURN,
	NK_TYPED_BIND,
	NK_VAR from "@syntax/ast.ms",
)

fn is_name(scan &Scan, id UInt32, name &String) Bool {
	return (
		id != 0 and scan.ast.tag(id) == NK_IDENT
		and name_of(scan, scan.ast.lhs(id)) == name
	)
}

// Whether `id` or anything below it flushes, closes, hands off or captures `name`.
fn uses(scan &Scan, id UInt32, name &String) Bool {
	ast := scan.ast
	tag := ast.tag(id)
	if tag == NK_LAMBDA { return true }
	if tag == NK_RETURN and is_name(scan, ast.lhs(id), name) { return true }
	if (
		(tag == NK_ASSIGN or tag == NK_LET or tag == NK_VAR)
		and is_name(scan, ast.rhs(id), name)
	) {
		return true
	}

	if tag == NK_CALL_EXPR {
		callee := ast.lhs(id)
		at := ast.rhs(id).to_int()
		count := ast.extra[at].to_int()

		if (
			ast.tag(callee) == NK_MEMBER and is_name(scan, ast.lhs(callee), name)
			and count == 0
		) {
			method := name_of(scan, ast.rhs(callee))
			if method == "flush" or method == "commit" or method == "close" {
				return true
			}
		}

		for arg in 0..count {
			value := ast.extra[at + 1 + arg]
			shown := if ast.tag(value) == NK_NAMED_ARG { ast.rhs(value) } else { value }
			if is_name(scan, shown, name) { return true }
		}
	}

	for child in children(ast, id) {
		if child != 0 and uses(scan, child, name) { return true }
	}
	return false
}

// The binding a statement makes: its name and initial value, or "" and 0.
fn binding(scan &Scan, id UInt32) String {
	ast := scan.ast
	tag := ast.tag(id)
	if tag == NK_LET or tag == NK_VAR or tag == NK_TYPED_BIND {
		return name_of(scan, ast.lhs(id))
	}

	return ""
}

fn initial(scan &Scan, id UInt32) UInt32 {
	ast := scan.ast
	if ast.tag(id) == NK_TYPED_BIND { return ast.extra[ast.rhs(id).to_int() + 2] }

	return ast.rhs(id)
}

fn base_name(ty &String) String {
	cut := ty.index_of("[") or ty.length()
	return ty.slice(0, cut).clone()
}

// Every unflushed resource bound directly in block `id`.
export fn lint_resources(
	scan &Scan, hir &HirModule, file UInt32, meta &TypeMeta, id UInt32,
	var findings &List[LintFinding]
) Void {
	ast := scan.ast
	statements := children(ast, id)

	for i in 0..statements.length().to_int_wrapping() {
		stmt := statements[i]
		name := binding(scan, stmt)
		if name == "" or name == "_" { continue }

		value := initial(scan, stmt)
		if value == 0 { continue }

		ty := base_name(type_of_node(hir, file, value))
		method := meta.unflushed.get(ty)
		if method == null { continue }

		var satisfied = false
		for j in (i + 1)..statements.length().to_int_wrapping() {
			if uses(scan, statements[j], name) { satisfied = true }
		}
		if satisfied { continue }

		findings.append(lint_finding(
			"MSL114",
			start_of(scan, stmt),
			f"Resource '{name}' is closed at scope end without calling {method}(); call {name}.{method}()? before the scope ends, or close it explicitly",
		))
	}
}
