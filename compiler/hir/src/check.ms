// ms: allow_effect std.fs.read

// Public entry point for single-file AST -> packed SoA HIR type checking.
import (
	check_ast_impl from "./check_decl.ms",
	HirModule from "./hir.ms",
	Ast from "@syntax/ast.ms",
)

export fn check_ast(ast Ast) HirModule => check_ast_impl(ast)
