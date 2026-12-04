import (
	expect_equal, expect_true from "@std/test/test.ms",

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

fn check_diags(src String) List[String] {
	hir := check_project_src(src)
	return hir.diags.map(d => f"{d.code}: {d.message}")
}

test "range operator rejects non-Int end operand in for loop" {
	src := """
		export fn main() Int {
			for i in 0.."x" {
				return i
			}
			return 0
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3001: expected Int, found String (in argument 'end' of ..)",
	)?
}

test "range operator rejects non-Int start operand in expression" {
	src := """
		export fn main() Int {
			_r := "a"..3
			return 0
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3001: expected Int, found String (in argument 'start' of ..)",
	)?
}

test "indexing non-collection receiver reports MS3000" {
	src := """
		fn f() Int => return 1[0]
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: indexing requires List[T], Map[K, V] or Bytes; use the receiver's lookup method for other types",
	)?
}

test "indexing String reports dedicated MS3000 guidance" {
	src := """
		export fn main() Int {
			word := "abc"
			first := word[0]
			return 0
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: indexing a String by integer is not supported; use for c in s.chars(), s.scalar_at(offset, default) at a byte offset, or s.slice(start, end)",
	)?
}

test "calling a constant reports MS3000" {
	src := """
		A := 1
		fn f() Int {
			return A()
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: A is a constant, not a function; remove the parentheses and write A",
	)?
}

test "assigning to a function reports MS3000" {
	src := """
		fn helper() Int {
			return 1
		}
		fn f() Int {
			helper = 2
			return 0
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: cannot assign to function helper; assignment targets are 'var' bindings and type fields",
	)?
}

test "remainder on float operands reports MS3000" {
	src := """
		fn main() Void {
			x Float32 := 3.0
			y Float32 := 2.0
			_z := x % y
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: remainder requires integer operands, found Float32; convert to Int or use math functions",
	)?
}

test "callback arity mismatch reports MS3000 without cascade MS3080" {
	src := """
		fn apply(f fn(Int) Int, x Int) Int {
			return f(x)
		}
		export fn main() Int {
			print(apply((a, b) => a + b, 1))
			return 0
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: callback parameter count does not match its context; the context expects 1 parameter, found 2, so write exactly the parameters its context declares",
	)?
}

test "lambda parameter shadowing outer binding reports MS3000" {
	src := """
		export fn main() Int {
			x := 1
			f := x => return x + 1
			return f(x)
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 2)?
	expect_true(msgs[0].starts_with("MS3080: cannot infer callback parameter x"))?
	expect_equal(
		msgs[1],
		"MS3000: binding x shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'",
	)?
}

test "lambda duplicate parameter reports MS3000" {
	src := """
		fn apply2(f fn(Int, Int) Int) Int => return f(1, 2)
		fn main() Void {
			_r := apply2((a, a) => a)
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: duplicate parameter or field a; each name may appear once, so rename one",
	)?
}

test "calling a non-function field reports MS3000 and checks unknown named arg values" {
	src := """
		fn work() Bool {
			return (
				Error(
					value: CommandError.Failed(message: "command diagnostic")
				).message() != "command diagnostic"
			)
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 4)?
	expect_equal(
		msgs[0],
		"MS3004: unknown argument value; parameters of Error: details, kind, message",
	)?
	expect_true(msgs[1].starts_with("MS2001: unknown binding CommandError"))?
	expect_equal(
		msgs[2],
		"MS3003: missing argument message: String in call to Error; add 'message: <String>'",
	)?
	expect_equal(
		msgs[3],
		"MS3000: message is not a function (it has type String); only functions and methods can be called, so remove the (...) or call a function instead",
	)?
}

test "bound String.compare checks named argument parameter name" {
	src := """
		fn wrong() Int {
			compare := "a".compare
			return compare(value: "b")
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 2)?
	expect_equal(
		msgs[0],
		"MS3004: unknown argument value; parameters of compare: other",
	)?
	expect_equal(
		msgs[1],
		"MS3003: missing argument other: String in call to compare; add 'other: <String>'",
	)?
}
