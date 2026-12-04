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

fn diag_codes(src String) List[String] {
	hir := check_project_src(src)
	return hir.diags.map(d => d.code.clone())
}

test "non-recursive generic function called concretely does not emit spurious MS3040" {
	src := """
		fn identity[T](hold value T) &T {
			return value
		}

		fn call() Int {
			return identity(3)
		}
	"""
	expect_equal(diag_codes(src), [])?
}

test "generic function instantiated with explicit type argument does not emit spurious MS3040" {
	src := """
		fn count[T](values List[T]) Int => return values.length()

		fn probe() Int {
			values := [1, 2, 3]
			return count[Int](values)
		}
	"""
	expect_equal(diag_codes(src), [])?
}

test "unused generic helper calling a concretely used generic does not inherit stale mono_parent" {
	src := """
		fn leaf[T](x T) T => return x

		fn caller[T](x T) T => return leaf[T](x)

		fn main() Int => return leaf[Int](1)
	"""
	expect_equal(diag_codes(src), [])?
}

test "regular recursive generic function is accepted" {
	src := """
		fn repeat[T](value T) Never {
			return repeat[T](value)
		}
	"""
	expect_equal(diag_codes(src), [])?
}

test "expanding recursive generic function emits MS3040" {
	src := """
		fn grow[T](value T) Never {
			return grow[List[T]]([value])
		}
	"""
	codes := diag_codes(src)
	expect_equal(codes, ["MS3040"])?
}

test "mutually expanding recursive generic functions emit MS3040" {
	src := """
		fn a[T](x T) Never => return b[List[T]]([x])

		fn b[U](y U) Never => return a[U](y)
	"""
	codes := diag_codes(src)
	expect_true(codes.contains("MS3040"))?
}

test "failed generic inference emits MS3080 without cascading MS3040" {
	src := """
		fn f[T](value T? = null) Void => return

		fn call() Void => f()
	"""
	codes := diag_codes(src)
	expect_true(codes.contains("MS3080"))?
	expect_true(not codes.contains("MS3040"))?
}
