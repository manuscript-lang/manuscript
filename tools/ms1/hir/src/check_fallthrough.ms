// A function that returns a value ends every path with a return (C:
// `check/fallthrough.c`), using checked HIR types so `Never` calls stop flow
// and unresolved calls (`TY_ERROR`) produce `REACH_MAYBE`.
import (
	read_fn_ret_node from "./check_helpers.ms",
	Checker from "./check_state.ms",
	HIR_NONE,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_BREAK,
	HK_CALL,
	HK_CONTINUE,
	HK_EXPR_STMT,
	HK_IF,
	HK_IFACE_CALL,
	HK_INDIRECT_CALL,
	HK_LOCAL_DEF,
	HK_LOCAL_SET,
	HK_MATCH,
	HK_NULLABLE_WRAP,
	HK_RETURN,
	HK_TRY,
	HK_WHILE,
	HirModule from "./hir.ms",
	type_show from "./type_show.ms",
	TY_ERROR, TY_NEVER, TY_VOID, is_result_ty, result_idx from "./types.ms",
	AST_NONE, Ast, NK_BLOCK from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// Whether control can reach the end of a statement.
REACH_NO Int := 0
REACH_MAYBE Int := 1
REACH_YES Int := 2

type Flow {
	reach Int
	breaks Bool = false
}

fn falls() Flow => Flow(reach: REACH_YES)

fn maybe() Flow => Flow(reach: REACH_MAYBE)

fn stops() Flow => Flow(reach: REACH_NO)

fn join(a, b &Flow) Flow => Flow(
	reach: if a.reach > b.reach { a.reach } else { b.reach },
	breaks: a.breaks or b.breaks
)

fn sequence(before, next &Flow) Flow {
	if before.reach == REACH_NO {
		return Flow(reach: REACH_NO, breaks: before.breaks)
	}
	if before.reach == REACH_MAYBE and next.reach == REACH_YES {
		return Flow(reach: REACH_MAYBE, breaks: before.breaks or next.breaks)
	}

	return Flow(reach: next.reach, breaks: before.breaks or next.breaks)
}

fn hir_block_flow(hir &HirModule, node UInt32) Flow {
	if node == HIR_NONE { return falls() }
	if hir.tag(node) != HK_BLOCK { return hir_flow_of(hir, node) }

	var flow = falls()
	ex := hir.lhs(node).to_int()
	count := hir.rhs(node).to_int()
	for i in 0..count {
		flow = sequence(flow, hir_flow_of(hir, hir.extra[ex + i]))
	}
	return flow
}

fn hir_if_flow(hir &HirModule, node UInt32) Flow {
	cond_f := hir_flow_of(hir, hir.lhs(node))
	if cond_f.reach == REACH_NO { return cond_f }

	ex := hir.rhs(node).to_int()
	then_f := hir_block_flow(hir, hir.extra[ex])
	else_n := hir.extra[ex + 1]
	branch_f := if else_n == HIR_NONE {
		join(then_f, falls())
	} else {
		join(then_f, hir_block_flow(hir, else_n))
	}
	return Flow(reach: branch_f.reach, breaks: cond_f.breaks or branch_f.breaks)
}

fn hir_match_flow(hir &HirModule, node UInt32) Flow {
	ex := hir.rhs(node).to_int()
	arm_count := hir.extra[ex].to_int()
	var flow = stops()
	var pos = ex + 1

	for _ai in 0..arm_count {
		bind_count := hir.extra[pos + 2].to_int()
		body := hir.extra[pos + 3 + bind_count * 2]
		flow = join(flow, hir_block_flow(hir, body))
		pos += 4 + bind_count * 2
	}

	return flow
}

fn hir_while_flow(hir &HirModule, node UInt32) Flow {
	cond := hir.lhs(node)
	cond_f := hir_flow_of(hir, cond)
	forever := hir.tag(cond) == HK_BOOL_LIT and hir.lhs(cond) == 1
	body := hir_block_flow(hir, hir.rhs(node))
	reach := if not forever or body.breaks { REACH_YES } else { REACH_NO }
	return Flow(reach: reach, breaks: cond_f.breaks)
}

fn hir_flow_of(hir &HirModule, node UInt32) Flow {
	if node == HIR_NONE { return falls() }

	ty := hir.ty(node)
	if ty == TY_NEVER { return stops() }

	tag := hir.tag(node)
	if tag == HK_RETURN or tag == HK_CONTINUE { return stops() }
	if tag == HK_BREAK { return Flow(reach: REACH_NO, breaks: true) }
	if tag == HK_EXPR_STMT { return hir_flow_of(hir, hir.lhs(node)) }
	if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET {
		return hir_flow_of(hir, hir.rhs(node))
	}
	if tag == HK_IF { return hir_if_flow(hir, node) }
	if tag == HK_MATCH { return hir_match_flow(hir, node) }
	if tag == HK_WHILE { return hir_while_flow(hir, node) }
	if tag == HK_BLOCK { return hir_block_flow(hir, node) }

	if tag == HK_NULLABLE_WRAP or tag == HK_TRY {
		if hir_flow_of(hir, hir.lhs(node)).reach == REACH_NO { return stops() }
	}

	if tag == HK_CALL or tag == HK_INDIRECT_CALL {
		if (
			tag == HK_INDIRECT_CALL
			and hir_flow_of(hir, hir.lhs(node)).reach == REACH_NO
		) {
			return stops()
		}

		ex := hir.rhs(node).to_int()

		if ex < hir.extra.length().to_int_wrapping() {
			argc := hir.extra[ex].to_int()
			for k in 0..argc {
				if (
					ex + 1 + k < hir.extra.length().to_int_wrapping()
					and hir_flow_of(hir, hir.extra[ex + 1 + k]).reach == REACH_NO
				) {
					return stops()
				}
			}
		}
	}

	if tag == HK_IFACE_CALL {
		if hir_flow_of(hir, hir.lhs(node)).reach == REACH_NO { return stops() }

		ex := hir.rhs(node).to_int()

		if ex + 2 < hir.extra.length().to_int_wrapping() {
			argc := hir.extra[ex + 2].to_int()
			for k in 0..argc {
				if (
					ex + 3 + k < hir.extra.length().to_int_wrapping()
					and hir_flow_of(hir, hir.extra[ex + 3 + k]).reach == REACH_NO
				) {
					return stops()
				}
			}
		}
	}

	if (
		ty == TY_ERROR
		and (tag == HK_CALL or tag == HK_INDIRECT_CALL or tag == HK_IFACE_CALL)
	) {
		return maybe()
	}

	return falls()
}

// A plain function is reported at its `fn`, a method at its name after the receiver's
// dot.
fn fallthrough_at(cx &Checker, at &Span) Span {
	file := at.file.to_int()
	if file >= cx.sources.length().to_int_wrapping() { return at.clone() }

	bytes := cx.sources[file].view_bytes()
	var pos = at.start.to_int()
	while (
		pos < at.end.to_int() and bytes.get_or(pos.to_uint64_wrapping(), 0) != 46
		and bytes.get_or(pos.to_uint64_wrapping(), 0) != 40
	) {
		pos += 1
	}
	if bytes.get_or(pos.to_uint64_wrapping(), 0) != 46 { return at.clone() }

	return Span(at.file, (pos + 1).to_uint32() or 0, at.end)
}

export fn check_hir_fallthrough(
	var cx &Checker, fn_idx Int, ast &Ast, body_ast UInt32
) Void {
	if fn_idx < 0 or fn_idx >= cx.hir.funcs.length().to_int_wrapping() { return }
	if body_ast == AST_NONE or ast.tag(body_ast) != NK_BLOCK { return }

	f := cx.hir.funcs[fn_idx].clone()
	if f.is_extern or f.body == HIR_NONE { return }
	if f.ret_type == TY_VOID or f.ret_type == TY_ERROR {
		return
	}
	if is_result_ty(f.ret_type) and cx.result_ok(f.ret_type) == TY_VOID { return }
	if hir_block_flow(cx.hir, f.body).reach != REACH_YES { return }

	// A result type that is itself an error is no type a path could return.
	decl := cx.fn_decl_nodes[fn_idx]
	ex := ast.rhs(decl).to_int()
	ret_node := read_fn_ret_node(ast, ex, ast.extra[ex + 2].to_int())

	if ret_node != AST_NONE {
		ret := ast.span(ret_node)
		for d in cx.hir.diags {
			if (
				d.span.file == ret.file and d.span.start >= ret.start
				and d.span.start <= ret.end
			) {
				return
			}
		}
	}

	var ret = type_show(cx.hir, f.ret_type)

	if is_result_ty(f.ret_type) {
		ri := result_idx(f.ret_type)
		ret = f"Result[{type_show(cx.hir, cx.hir.result_oks[ri])}, {type_show(cx.hir, cx.hir.result_errs[ri])}]"
	}

	cx.report(
		fallthrough_at(cx, f.span),
		"MS3000",
		f"reachable fallthrough in function returning {ret}; end every path with 'return <{ret}>' (or make the last branch return)",
	)
}
