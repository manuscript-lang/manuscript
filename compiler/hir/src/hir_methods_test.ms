import (
	expect_equal from "@std/test/test.ms",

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

test "fallthrough: break in nested while condition reaches function end" {
	src := """
		fn f(x Int?) Int {
			while true {
				while (
					match x {
						n => true
						null => break
					}
				) {
					break
				}
			}
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: reachable fallthrough in function returning Int; end every path with 'return <Int>' (or make the last branch return)",
	)?
}

test "methods: Result or default reports logical operands error with get_or hint" {
	src := """
		fn parse(text String) Int! {
			return ok(text.length())
		}

		fn main() Void {
			print(parse("12") or 0)
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: logical operands require Bool, found Int! and Int; `or` gives a default only to an Optional: write `.get_or(default)` on a Result, or `?` to pass its error on",
	)?
}

test "methods: Optional or rejects mismatched right operand and accepts valid forms" {
	bad := """
		fn wrong(value Int?) Int {
			return value or "missing"
		}
	"""
	bad_msgs := check_diags(bad)
	expect_equal(bad_msgs.length(), 1)?
	expect_equal(
		bad_msgs[0],
		"MS3000: `or` on Int? needs Int or Int? on the right, found String",
	)?

	good := """
		fn ok_forms(a Int?, b Int?) Void {
			c := a or 5
			d Int? := b or a
			e := b or null
			print(f"{c} {d} {e}")
		}
	"""
	expect_equal(check_diags(good).length(), 0)?
}

test "methods: null comparison rejects non-nullable operand" {
	src := """
		fn run(n Int) Bool {
			return n == null
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3000: null has no type of its own here; compare a nullable with `x == null`, or compare plain values with each other, e.g. x == 3",
	)?
}

test "methods: equality requires Equal operands for functions and unbounded generics" {
	fn_eq := """
		fn invalid(value fn() Int) Bool {
			return value == value
		}
	"""
	fn_msgs := check_diags(fn_eq)
	expect_equal(fn_msgs.length(), 1)?
	expect_equal(
		fn_msgs[0],
		"MS3000: equality requires Equal operands; fn() Int has no equality, so give it 'fn fn() Int.equals(other: fn() Int) Bool' or compare fields",
	)?

	gen_eq := """
		fn unchecked_same[T](left T, right T) Bool {
			return left == right
		}
	"""
	gen_msgs := check_diags(gen_eq)
	expect_equal(gen_msgs.length(), 1)?
	expect_equal(
		gen_msgs[0],
		"MS3000: equality requires Equal operands; T has no equality, so give it 'fn T.equals(other: T) Bool' or compare fields",
	)?
}

test "methods: ordering requires Comparable bound on generic type parameter" {
	bad := """
		fn later[T](left, right T) Bool {
			return left > right
		}
	"""
	bad_msgs := check_diags(bad)
	expect_equal(bad_msgs.length(), 1)?
	expect_equal(
		bad_msgs[0],
		"MS3000: ordering requires Comparable operands; T has no order; bound it where it is declared, as in `[T Comparable]`",
	)?

	good_concrete := """
		fn later(a, b Int, x, y String) Bool {
			return a > b and x < y
		}
	"""
	expect_equal(check_diags(good_concrete), List[String]())?

	good_cmp := """
		interface Comparable {
			fn compare(other Comparable) Int
		}

		fn later[T Comparable](left, right T) Bool {
			return left > right
		}
	"""
	cmp_ms3000 := check_diags(good_cmp).filter(m => m.starts_with("MS3000:"))
	expect_equal(cmp_ms3000, List[String]())?
}

test "methods: arithmetic rejects non-numeric operands and float remainder" {
	sub_str := """
		fn f() String => return "a" - "b"
	"""
	sub_msgs := check_diags(sub_str)
	expect_equal(sub_msgs.length(), 1)?
	expect_equal(sub_msgs[0], "MS3000: arithmetic requires numeric operands")?

	rem_f32 := """
		fn f() Float32 {
			rem Float32 := 1.5
			return rem % rem
		}
	"""
	rem_msgs := check_diags(rem_f32)
	expect_equal(rem_msgs.length(), 1)?
	expect_equal(
		rem_msgs[0],
		"MS3000: remainder requires integer operands, found Float32; convert to Int or use math functions",
	)?
}

test "methods: Set.map rejects non-Hashable element type" {
	float_set := """
		fn wrong(value Set[Int]) Void {
			output := value.map(n => n.to_float())
		}
	"""
	f_msgs := check_diags(float_set)
	expect_equal(f_msgs.length(), 1)?
	expect_equal(
		f_msgs[0],
		"MS3021: Float does not satisfy Hashable; Float has no Hashable implementation, so wrap it in a type with an Int or String key, or use Decimal",
	)?

	gen_set := """
		fn wrong[U](value Set[Int], transform fn(Int) U) Void {
			output := value.map(transform)
		}
	"""
	g_msgs := check_diags(gen_set)
	expect_equal(g_msgs.length(), 1)?
	expect_equal(
		g_msgs[0],
		"MS3021: U does not satisfy Hashable; pass a type that already implements it",
	)?
}

test "methods: range expression rejects non-Int operands" {
	src := """
		fn f() List[Int] {
			return 0.."x"
		}
	"""
	msgs := check_diags(src)
	expect_equal(msgs.length(), 1)?
	expect_equal(
		msgs[0],
		"MS3001: expected Int, found String (in argument 'end' of ..)",
	)?
}
