import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	check_project_hir from "./check_project.ms",
	HirModule from "./hir.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn check_project_src(src String) HirModule {
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	return check_project_hir(graph)
}

fn check_with_source(src String) List[String] {
	hir := check_project_src(src)
	return hir.diags.map(d => f"{d.code}: {d.message}")
}

test "result: bare value rejected for Result return" {
	src := """
		fn bad() Int! {
			return 1
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].starts_with(
			"MS3001: expected Int!, found Int (in the return value); wrap the value in ok(...)"
		)
	)?
}

test "result: postfix try in lambda requires Result return" {
	src := """
		fn width(text String) Int! => ok(text.length())
		fn total(items List[String]) Int! {
			widths := items.map(item => width(item)?)
			return ok(widths.length())
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"'?' inside a lambda returns from the lambda, whose result is Int"
		)
	)?
}

test "result: postfix try in block lambda checks error mismatch against inferred return" {
	src := """
		type ErrA { msg String }
		type ErrB { msg String }
		fn fail_a() Result[Int, ErrA] => error(ErrA("a"))
		fn fail_b() Result[Int, ErrB] => error(ErrB("b"))
		fn take_fn(f fn() Result[Int, ErrA]) Void { void f() }
		fn run() Void {
			f := () => {
				a := fail_a()?
				b := fail_b()?
				if a + b == 0 {
					return fail_a()
				}
				return fail_a()
			}
			take_fn(f)
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"'?' requires the same error type; this function returns Result[Int, ErrA] but the operand fails with ErrB"
		)
	)?
}

test "result: for over ReadStream requires enclosing Result with matching error" {
	src := """
		type Stream { done Bool }
		fn var Stream.next() Int?! => ok(null)

		fn plain() Void {
			var s = Stream(true)
			for x in s {
				void x
			}
		}

		fn wrong_err() Void!String {
			var s = Stream(true)
			for x in s {
				void x
			}
			return ok()
		}

		fn in_lambda() Void {
			f := () => {
				var s = Stream(true)
				for x in s {
					void x
				}
			}
			f()
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 3)?
	expect_true(msgs[0].contains("iterating a ReadStream propagates read errors"))?
	expect_true(
		msgs[1].contains(
			"iterating a ReadStream requires the same error type; this function returns Result[Void, String] but the stream fails with Error"
		)
	)?
	expect_true(
		msgs[2].contains(
			"iterating a ReadStream inside a lambda propagates errors from the lambda, whose result is Void"
		)
	)?
}

test "result: postfix try on non-Result and Optional diagnostics" {
	src := """
		fn nothing() Void { return }
		fn bad_operand() Void! {
			nothing()?
			return ok()
		}
		fn opt_in_int(x Int?) Int {
			v := x?
			return v
		}
		fn opt_in_result(x Int?) Int! {
			v := x?
			return ok(v)
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 3)?
	expect_true(msgs[0].contains("'?' requires a Result or an Optional, found Void"))?
	expect_true(
		msgs[1].contains(
			"'?' on an Optional leaves the function when the value is absent, so the function must return an Optional or Void"
		)
	)?
	expect_true(
		msgs[2].contains(
			"'?' on an Optional leaves the function when the value is absent, but this function returns a Result"
		)
	)?
}

test "result: postfix try span starts at operand" {
	src := "fn get() Int! => ok(1)\nfn bad() Int {\n    v := get()?\n    return v\n}\n"
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].span.start, 47)?
}

test "result: if binding requires Optional or Result" {
	src := """
		fn bad() Void {
			items := [1, 2]
			if item := items[0] {
				void item
			}
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"an if binding requires an Optional or Result, found Int"
		)
	)?
}

test "result: error() checks argument type against expected Result error" {
	src := """
		fn bad_err() Int! {
			return error("negative")
		}
		fn bad_custom_err() Result[Int, String] {
			return error(7)
		}
	"""
	msgs := check_with_source(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains(
			"expected Error, found String (in argument 'cause' of error)"
		)
	)?
	expect_true(
		msgs[1].contains(
			"expected String, found Int (in argument 'cause' of error)"
		)
	)?
}

test "result: callback returning T for generic U! parameter reports MS3000 with ok fix" {
	src := """
		fn spawn[U](work fn() U!) Int => 0
		fn compute() Int => 1
		fn bad() Int {
			return spawn(() => compute())
		}
	"""
	hir := check_project_src(src)
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_true(
		hir.diags[0].message.contains(
			"the callback returns Int, but this parameter needs a function returning U!"
		)
	)?
	expect_true(hir.diags[0].has_fix)?
	expect_equal(hir.diags[0].fix_replacement, "ok(compute())")?
}
