import (
	expect_equal, expect_true from "@std/test/test.ms",

	bundled_effects from "./effects.ms",
	is_extern_flag from "@hir/check_helpers.ms",
	Ast, is_bodiless_flag from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

fn first_fn_flags(ast Ast) UInt32 {
	decl := ast.decls[0]
	return ast.extra[ast.rhs(decl).to_int() + 1]
}

test "bundled_effects uses parser extern and bodiless flags instead of body shape" {
	extern_src := "extern fn raw_call(x Int) Void\n"
	extern_ast := parse(0, extern_src)
	expect_true(is_extern_flag(first_fn_flags(extern_ast)))?
	expect_true(not is_bodiless_flag(first_fn_flags(extern_ast)))?
	expect_equal(bundled_effects(extern_src, extern_ast, 10), "")?

	stub_src := "fn List[T].length() Int { ... }\n"
	stub_ast := parse(0, stub_src)
	expect_true(not is_extern_flag(first_fn_flags(stub_ast)))?
	expect_true(is_bodiless_flag(first_fn_flags(stub_ast)))?
	expect_equal(bundled_effects(stub_src, stub_ast, 11), "")?

	body_src := "// ms: effect std.console.write\nexport fn say(s String) Void {\n\treturn\n}\n"
	body_ast := parse(0, body_src)
	expect_true(not is_extern_flag(first_fn_flags(body_ast)))?
	expect_true(not is_bodiless_flag(first_fn_flags(body_ast)))?
	expect_equal(bundled_effects(body_src, body_ast, 42), "effects: std.console.write")?

	pure_src := "export fn id(x Int) Int {\n\treturn x\n}\n"
	expect_equal(
		bundled_effects(pure_src, parse(0, pure_src), 10),
		"effects: pure (ambient authority only)",
	)?

	arrow_src := "export fn one() Int => 1\n"
	expect_equal(
		bundled_effects(arrow_src, parse(0, arrow_src), 10),
		"effects: pure (ambient authority only)",
	)?
}
