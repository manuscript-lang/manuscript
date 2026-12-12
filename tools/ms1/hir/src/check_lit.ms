// Canonical Decimal import checks (MS2002) and unknown-type annotation checks
// inside rejected module-level constant initializers (MS2001).
import (
	Checker from "./check_state.ms",
	check_type_node_unknowns, report_unknown_binding from "./resolve_diag.ms",
	is_intrinsic_name,
	is_prelude_constructor_name,
	is_prelude_type_name from "./resolve_prelude.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_EXPR_STMT,
	NK_FLOAT_LIT,
	NK_FOR,
	NK_IDENT,
	NK_IF,
	NK_INDEX,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_RANGE,
	NK_RETURN,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

fn is_rejected_const_decl(cx &Checker, span &Span) Bool {
	for d in cx.hir.diags {
		if (
			d.code == "MS3070" and d.span.file == span.file
			and d.span.start >= span.start and d.span.start < span.end
		) {
			return true
		}
	}
	return false
}

fn in_any_span(pos UInt32, spans &List[Span]) Bool {
	for sp in spans {
		if pos >= sp.start and pos < sp.end { return true }
	}
	return false
}

// Reports MS2002 once per user module that uses a Decimal literal (`12.50d`, `100d`)
// without importing `Decimal` from `@std/math/decimal.ms`.
export fn check_decimal_imports(var cx &Checker, graph &ProjectGraph) Void {
	for mi in 0..graph.modules.length().to_int_wrapping() {
		mod := graph.modules[mi]
		if mod.is_stdlib { continue }

		sid := cx.scopes[mi].structs.get("Decimal")
		has_canonical := (
			sid != null and sid.to_int() < cx.struct_mod_ids.length().to_int_wrapping()
			and graph.modules[cx.struct_mod_ids[sid.to_int()]].is_stdlib
		)
		if has_canonical { continue }

		var already = false

		for d in cx.hir.diags {
			if d.span.file != mod.id { continue }

			if (
				d.message.starts_with("Decimal literal requires")
				or d.message.starts_with("unknown type Decimal")
				or d.message.starts_with("unknown binding Decimal")
			) {
				already = true
				break
			}
		}

		if already { continue }

		var found = false
		var best = Span(mod.id, 0, 0)
		ast := mod.ast

		// Rejected module constants are not typechecked in C, so Decimal literals
		// inside them do not trigger the canonical import diagnostic.
		var rejected_consts = List[Span]()

		for decl in ast.decls {
			if ast.tag(decl) != NK_CONST_DECL or ast.lhs(decl) == 0 { continue }

			dsp := ast.span(decl)
			if is_rejected_const_decl(cx, dsp.clone()) {
				rejected_consts.append(dsp.clone())
			}
		}

		for ni in 1..ast.tags.length().to_int_wrapping() {
			node := ni.to_uint32() or 0
			if ast.tag(node) != NK_FLOAT_LIT { continue }

			ftxt := ast.strings.get(ast.lhs(node))
			if not ftxt.ends_with("d") and not ftxt.ends_with("D") { continue }

			sp := ast.span(node)
			if in_any_span(sp.start, rejected_consts) { continue }

			if not found or sp.start < best.start {
				best = sp.clone()
				found = true
			}
		}

		if not found { continue }

		cx.hir.diags.append(Diagnostic(
			"resolution",
			best,
			"Decimal literal requires the canonical Decimal import; add: import Decimal from \"@std/math/decimal.ms\"",
			code: "MS2002",
			has_fix: true,
			fix_span: Span(mod.id, 0, 0),
			fix_replacement: "import Decimal from \"@std/math/decimal.ms\"\n",
		))
	}
}

fn is_known_const_binding(cx &Checker, name &String) Bool {
	if (
		is_prelude_type_name(name) or is_intrinsic_name(name)
		or is_prelude_constructor_name(name) or name == "print" or name == "eprint"
		or name == "panic" or name == "assert" or name == "format"
	) {
		return true
	}

	sc := cx.scopes[cx.scope_mod]
	if (
		sc.fns.contains(name) or sc.structs.contains(name) or sc.enums.contains(name)
		or sc.consts.contains(name) or sc.const_types.contains(name)
		or sc.const_exprs.contains(name) or sc.aliases.contains(name)
	) {
		return true
	}

	for eid in sc.enums.values() {
		en := cx.hir.enums[eid.to_int()]
		for cname in en.case_names {
			if cname == name { return true }
		}
	}

	return false
}

// Walks a rejected constant initializer to report unknown types written in annotations
// (such as lambda signatures) and unknown bindings outside calls/lambdas, matching C's
// `scope_walk.c`.
fn walk_const_type_unknowns(var cx &Checker, ast &Ast, node UInt32, in_call Bool) Void {
	if node == AST_NONE { return }

	tag := ast.tag(node)

	if tag == NK_IDENT {
		if in_call { return }

		name := ast.strings.get(ast.lhs(node)).clone()
		if not is_known_const_binding(cx, name) {
			report_unknown_binding(cx, ast.span(node).clone(), name)
		}
		return
	}

	if tag == NK_LAMBDA {
		ex := ast.lhs(node).to_int()
		pcount := ast.extra[ex].to_int()

		if (
			ex + 1 + pcount < ast.extra.length().to_int_wrapping()
			and ast.extra[ex + 1 + pcount] == 1
		) {
			for k in 0..pcount + 1 {
				at := ex + 2 + pcount + k
				if (
					at < ast.extra.length().to_int_wrapping()
					and ast.extra[at] != AST_NONE
				) {
					check_type_node_unknowns(cx, ast, ast.extra[at])
				}
			}
		}

		walk_const_type_unknowns(cx, ast, ast.rhs(node), true)
		return
	}

	if tag == NK_TYPED_BIND {
		ex := ast.rhs(node).to_int()
		check_type_node_unknowns(cx, ast, ast.extra[ex + 1])
		walk_const_type_unknowns(cx, ast, ast.extra[ex + 2], in_call)
		return
	}

	if tag == NK_TYPE_APPLY {
		walk_const_type_unknowns(cx, ast, ast.lhs(node), in_call)

		ex := ast.rhs(node).to_int()
		cnt := ast.extra[ex].to_int()
		for k in 0..cnt {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1 + k])
		}
		return
	}

	if tag == NK_CALL or tag == NK_CALL_EXPR {
		if tag == NK_CALL_EXPR {
			walk_const_type_unknowns(cx, ast, ast.lhs(node), true)
		}

		ex := ast.rhs(node).to_int()
		argc := ast.extra[ex].to_int()
		for k in 0..argc {
			walk_const_type_unknowns(cx, ast, ast.extra[ex + 1 + k], true)
		}
		return
	}

	if tag == NK_BLOCK {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		for k in 0..cnt {
			walk_const_type_unknowns(cx, ast, ast.extra[ex + k], in_call)
		}
		return
	}

	if tag == NK_LIST_LIT {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		for k in 0..cnt {
			walk_const_type_unknowns(cx, ast, ast.extra[ex + k], in_call)
		}
		return
	}

	if tag == NK_MAP_LIT {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int() * 2
		for k in 0..cnt {
			walk_const_type_unknowns(cx, ast, ast.extra[ex + k], in_call)
		}
		return
	}

	if tag == NK_BINARY {
		ex := ast.rhs(node).to_int()
		walk_const_type_unknowns(cx, ast, ast.extra[ex], in_call)
		walk_const_type_unknowns(cx, ast, ast.extra[ex + 1], in_call)
		return
	}

	if tag == NK_IF {
		walk_const_type_unknowns(cx, ast, ast.lhs(node), in_call)

		ex := ast.rhs(node).to_int()
		walk_const_type_unknowns(cx, ast, ast.extra[ex], in_call)
		walk_const_type_unknowns(cx, ast, ast.extra[ex + 1], in_call)
		return
	}

	if tag == NK_FOR {
		ex := ast.rhs(node).to_int()
		walk_const_type_unknowns(cx, ast, ast.extra[ex], in_call)
		walk_const_type_unknowns(cx, ast, ast.extra[ex + 1], in_call)
		return
	}

	if tag == NK_MATCH {
		walk_const_type_unknowns(cx, ast, ast.lhs(node), in_call)

		ex := ast.rhs(node).to_int()
		arms := ast.extra[ex].to_int()
		for k in 0..arms {
			walk_const_type_unknowns(cx, ast, ast.extra[ex + 1 + k * 2 + 1], in_call)
		}
		return
	}

	if (
		tag == NK_UNARY or tag == NK_LET or tag == NK_VAR or tag == NK_ASSIGN
		or tag == NK_NAMED_ARG
	) {
		walk_const_type_unknowns(cx, ast, ast.rhs(node), in_call)
		return
	}

	if (
		tag == NK_MEMBER or tag == NK_RETURN or tag == NK_EXPR_STMT
		or tag == NK_VOID_STMT or tag == NK_TRY
	) {
		walk_const_type_unknowns(cx, ast, ast.lhs(node), in_call)
		return
	}

	if (
		tag == NK_WHILE or tag == NK_ASSIGN_TARGET or tag == NK_INDEX or tag == NK_RANGE
	) {
		walk_const_type_unknowns(cx, ast, ast.lhs(node), in_call)
		walk_const_type_unknowns(cx, ast, ast.rhs(node), in_call)
	}
}

export fn check_const_type_unknowns(var cx &Checker, mod &Module, value UInt32) Void {
	walk_const_type_unknowns(cx, mod.ast, value, false)
}
