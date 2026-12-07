import (
	expect_equal from "@std/test/test.ms",

	callee_of_node,
	decl_of_node,
	tag_of_node,
	type_id_of_node,
	type_of_node from "./lint_types.ms",
	HIR_NONE, HK_CALL, HK_INT_LIT, hir_module_new from "@hir/hir.ms",
	TY_ERROR, TY_INT, TY_STRING from "@hir/types.ms",
	Span from "@syntax/span.ms",
)

test "HIR node lookups read type, tag, callee, and decl directly by AST node id without span collisions" {
	var hir = hir_module_new()
	hir.ast_nodes = [[HIR_NONE, HIR_NONE, HIR_NONE, HIR_NONE]]
	hir.ast_decls = [Map[UInt32, UInt32]()]

	// Two distinct AST nodes (1 and 2) sharing the exact same source span [10, 15):
	// node-id lookup keeps them distinct where a span-keyed index would collide.
	shared := Span(0, 10, 15)
	h_int := hir.add_node(HK_INT_LIT, TY_INT, 0, 0, shared.clone())
	h_call := hir.add_node(HK_CALL, TY_STRING, 7, 0, shared)
	hir.record_ast_node(0, 1, h_int)
	hir.record_ast_node(0, 2, h_call)
	hir.record_ast_decl(0, 3, 7)
	expect_equal(type_of_node(hir, 0, 1), "Int")?
	expect_equal(type_id_of_node(hir, 0, 1), TY_INT)?
	expect_equal(tag_of_node(hir, 0, 1), HK_INT_LIT)?
	expect_equal(callee_of_node(hir, 0, 1) == null, true)?
	expect_equal(type_of_node(hir, 0, 2), "String")?
	expect_equal(type_id_of_node(hir, 0, 2), TY_STRING)?
	expect_equal(tag_of_node(hir, 0, 2), HK_CALL)?
	expect_equal(callee_of_node(hir, 0, 2) or 0, 7)?
	expect_equal(decl_of_node(hir, 0, 3) or 0, 7)?
	expect_equal(decl_of_node(hir, 0, 99) == null, true)?
	expect_equal(type_of_node(hir, 0, 99), "")?
	expect_equal(type_id_of_node(hir, 0, 99), TY_ERROR)?
}
