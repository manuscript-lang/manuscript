// Match exhaustiveness checking hook (extended in M3 for MS3xxx diagnostics).
import (
	Checker from "./check_state.ms",
	Ast from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

export fn check_match_exhaustiveness(
	var cx Checker,
	ast Ast,
	scrut_ty,
	match_node UInt32,
	move span Span,
) Void {
	void cx
	void ast
	void scrut_ty
	void match_node
	void span
}
