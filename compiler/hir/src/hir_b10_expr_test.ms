import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
	HirModule from "./hir.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn check_src(src String) HirModule {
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

fn diag_lines(src String) List[String] {
	hir := check_src(src)
	return hir.diags.map(d => f"{d.code}: {d.message}")
}

test "bare concrete type pattern on interface requires receiver binding" {
	src := """
		type item {
			n Int
		}

		interface Get {
			fn get() Int
		}

		fn item.get() Int => self.n

		fn read(value Get) Int {
			match value {
				item => return 0
				_ => return 0
			}
		}
	"""
	diags := diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3000"))?
	expect_true(
		diags[0].contains(
			"concrete type pattern requires exactly one receiver binding"
		)
	)?
}

test "bare enum case with payload reports payload arity mismatch" {
	src := """
		enum Keyword {
			case(value Int)
		}

		fn read(value Keyword) Int {
			match value {
				case => return 0
			}
		}
	"""
	diags := diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3000"))?
	expect_true(
		diags[0].contains(
			"case payload arity mismatch; case has 1 payload fields, found 0 bindings"
		)
	)?
}

test "generic concrete type pattern on interface requires explicit type arguments" {
	src := """
		type Box[T] {
			item T
		}

		interface Named {
			fn name() String
		}

		fn Box[T].name() String => "box"

		fn wrong(item Named) String {
			match item {
				Box(value) => return value.name()
				_ => return item.name()
			}
		}
	"""
	diags := diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3000"))?
	expect_true(
		diags[0].contains(
			"concrete type pattern requires explicit type arguments; write e.g. Box[Int]"
		)
	)?
}

test "nullable arm binding reports shadowing of outer binding" {
	src := """
		fn use[T](value T?) T {
			match value {
				value => return value
				null => return use(value)
			}
		}
	"""
	diags := diag_lines(src)
	expect_true(
		diags.any(
			d => (
				d.contains("MS3000")
				and d.contains("binding value shadows an outer binding")
			)
		)
	)?
}

test "type name used as a value reports MS3000" {
	src := """
		fn use(value Int?) Int {
			match value {
				n => return Int
				null => return 0
			}
		}
	"""
	diags := diag_lines(src)
	expect_true(
		diags.any(
			d => (
				d.contains("MS3000")
				and d.contains("Int is a type name, not a value")
			)
		)
	)?
}

test "unspecialized generic function value reports MS3000" {
	src := """
		fn id[T](x T) T => x

		fn f() Int {
			g := id
			return g(1)
		}
	"""
	diags := diag_lines(src)
	expect_true(
		diags.any(
			d => (
				d.contains("MS3000")
				and d.contains(
					"a generic function value requires explicit specialization; write id[Type]"
				)
			)
		)
	)?
}

test "assignment type mismatch reports MS3001 with conversion hint" {
	src := """
		fn example() Void {
			var remaining = 3
			remaining = 2.0
		}
	"""
	diags := diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3001"))?
	expect_true(diags[0].contains("expected Int, found Float"))?
	expect_true(diags[0].contains("truncate_to_int"))?
}

test "empty literals report List[Never] and Map[Never, Never] mismatches and MS3080 without context" {
	src_set := """
		fn main() Void {
			var names Set[String] = []
			var seen Set[Int] = {}
			count Int := []
			print(names.length() + seen.length() + count)
		}
	"""
	set_diags := diag_lines(src_set)
	expect_true(
		set_diags.any(
			d => d.contains("expected Set[String], found List[Never]")
		)
	)?
	expect_true(
		set_diags.any(
			d => d.contains("expected Set[Int], found Map[Never, Never]")
		)
	)?
	expect_true(set_diags.any(d => d.contains("expected Int, found List[Never]")))?

	src_untyped := """
		fn count[T](values List[T]) Int => values.length()

		fn main() Void {
			print(count([]))
			unknown := []
			table := {}
			print(unknown.length() + table.length())
		}
	"""
	untyped_diags := diag_lines(src_untyped)
	expect_equal(untyped_diags.length(), 3)?
	expect_true(
		untyped_diags[0].contains("MS3080") and untyped_diags[0].contains(
			"cannot infer list element type"
		)
	)?
	expect_true(
		untyped_diags[1].contains("MS3080") and untyped_diags[1].contains(
			"cannot infer list element type"
		)
	)?
	expect_true(
		untyped_diags[2].contains("MS3080") and untyped_diags[2].contains(
			"cannot infer map key and value types"
		)
	)?
}

test "null assigned to interface reports MS3080" {
	src := """
		fn main() Void {
			r Equal := null
			void r
		}
	"""
	diags := diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3080"))?
	expect_true(diags[0].contains("cannot infer the type of null"))?
}

test "some(...) constructor reports MS3000" {
	src := """
		fn pick(n Int) Int? {
			if n > 2 { return some(n * 2) }
			return null
		}
	"""
	diags := diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3000"))?
	expect_true(diags[0].contains("there is no some(...)"))?
}

test "Result[T, E].ok mismatch and uninferred ok(?) inside try" {
	src_mismatch := """
		fn wrong() String! {
			return Result[Int, Error].ok(value: 1)
		}
	"""
	m_diags := diag_lines(src_mismatch)
	expect_equal(m_diags.length(), 1)?
	expect_true(m_diags[0].contains("MS3001"))?
	expect_true(m_diags[0].contains("expected String!, found Int!"))?

	src_try := """
		fn unknown() Result[Int, Error] {
			number Int := ok(1)?
			return ok(number)
		}
	"""
	t_diags := diag_lines(src_try)
	expect_equal(t_diags.length(), 2)?
	expect_true(
		t_diags[0].contains("MS3080") and t_diags[0].contains(
			"cannot infer constructor type argument E"
		)
	)?
	expect_true(
		t_diags[1].contains("MS3000") and t_diags[1].contains(
			"the operand fails with <invalid>"
		)
	)?
}

test "function values reject labeled arguments with MS3004 and MS3003" {
	src := """
		fn identity(value Int) Int => value
		fn join(first String, second String) String => first + second

		fn main() Int {
			combine fn(String, String) String := join
			text := combine(first: "a", second: "b")
			copy := identity
			copied := copy(value: 3)
			void text
			return copied
		}
	"""
	diags := diag_lines(src)
	expect_true(
		diags.any(
			d => (
				d.contains("MS3004")
				and d.contains(
					"unknown argument first; function values take positional arguments (String, String)"
				)
			)
		)
	)?
	expect_true(
		diags.any(
			d => (
				d.contains("MS3004")
				and d.contains(
					"unknown argument second; function values take positional arguments (String, String)"
				)
			)
		)
	)?
	expect_true(
		diags.any(
			d => (
				d.contains("MS3003")
				and d.contains(
					"missing argument 1: String in call to combine"
				)
			)
		)
	)?
	expect_true(
		diags.any(
			d => (
				d.contains("MS3004")
				and d.contains(
					"unknown argument value; function values take positional arguments (Int)"
				)
			)
		)
	)?
}

test "expression lambda return mismatch and error-param non-cascade" {
	src_ret := """
		fn wrong(value Map[String, Int]) Void {
			output := value.filter((k, n) => n)
			void output
		}
	"""
	r_diags := diag_lines(src_ret)
	expect_true(
		r_diags.any(
			d => (
				d.contains("MS3001")
				and d.contains(
					"expected Bool, found Int (in the return value)"
				)
			)
		)
	)?

	src_err := """
		fn f() Int {
			g := fn(x) Int => x + 1
			h := x => x + 1
			return g(1) + h(2)
		}
	"""
	e_diags := diag_lines(src_err)
	expect_equal(e_diags.length(), 2)?
	expect_true(
		e_diags.all(
			d => (
				d.contains("MS3080")
				and d.contains("cannot infer callback parameter x")
			)
		)
	)?
}

test "for_each method value and mutating method value on rvalue report MS3000" {
	src_fe := """
		fn main() Void {
			var xs = [1, 2]
			each := xs.for_each
			void each
		}
	"""
	fe_diags := diag_lines(src_fe)
	expect_equal(fe_diags.length(), 1)?
	expect_true(fe_diags[0].contains("MS3000"))?
	expect_true(
		fe_diags[0].contains(
			"this method takes a callback that can change the receiver's elements"
		)
	)?
}
