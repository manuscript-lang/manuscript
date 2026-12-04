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

test "redeclaring prelude Equal and Hashable reports MS2001 without crashing" {
	src := """
		interface Equal {
			fn equals(other Equal) Bool
		}

		interface Hashable {
			fn hash() Int
		}
		"""
	ds := diag_lines(src)
	expect_equal(ds.length(), 2)?
	expect_true(ds[0].contains("MS2001: declaration Equal reuses a prelude name"))?
	expect_true(ds[1].contains("MS2001: declaration Hashable reuses a prelude name"))?
}

test "method receiver concrete type arguments are accepted without intrinsic tparam error" {
	src := """
		interface Read[V] {
			fn get() V
		}

		type Box[T] {
			value T
		}

		fn Box[Int].get() Int {
			return self.value
		}
		"""
	ds := diag_lines(src)
	expect_equal(ds.length(), 0)?
}

test "method receiver repeated type parameter does not report duplicate tparam" {
	src := """
		type Pair[A, B] {
			a A
			b B
		}

		fn Pair[A, A].n() Int {
			return 1
		}
		"""
	ds := diag_lines(src)
	expect_equal(ds.length(), 0)?
}

test "mismatch hints cover Error from String, null into plain value, and empty context" {
	src_err := """
		fn fail_msg() Error {
			return "boom"
		}
		"""
	ds_err := diag_lines(src_err)
	expect_true(
		ds_err.any(
			d => d.contains("String does not convert to Error implicitly")
		)
	)?

	src_null := """
		fn main() Void {
			x Int := null
		}
		"""
	ds_null := diag_lines(src_null)
	expect_true(
		ds_null.any(
			d => d.contains(
				"null is absent, so it fits only an Optional position"
			)
		)
	)?

	src_assign := """
		fn main() Void {
			var remaining = 1
			remaining = 1.5
		}
		"""
	ds_assign := diag_lines(src_assign)
	expect_true(
		ds_assign.any(
			d => d.contains("MS3001: expected Int, found Float; Float")
		)
	)?
	expect_true(not ds_assign.any(d => d.contains("(in )")))?
}

test "builtin primitive constructors report MS3000 idiom and redeclared Int suppresses cascade" {
	src_int := """
		fn main() Void {
			a := Int("1")
		}
		"""
	ds_int := diag_lines(src_int)
	expect_true(
		ds_int.any(
			d => d.contains(
				"MS3000: this type has no source constructor: Int is built in"
			)
		)
	)?

	src_str := """
		fn main() Void {
			a := String(1)
		}
		"""
	ds_str := diag_lines(src_str)
	expect_true(
		ds_str.any(
			d => d.contains(
				"MS3000: this type has no source constructor: String is built in"
			)
		)
	)?

	src_redecl := """
		type Int {
			x Int
		}

		fn f() Int {
			t := Int(x: 2)
			return 0
		}
		"""
	ds_redecl := diag_lines(src_redecl)
	expect_equal(ds_redecl.length(), 1)?
	expect_true(ds_redecl[0].contains("MS2001: duplicate or intrinsic name Int"))?
}

test "sized int, uint, uint64, hex int, and float32 literal range diagnostics" {
	src := """
		fn main() Void {
			too_big Int8 := 128
			too_small Int8 := -129
			wide Int32 := 3000000000
			hot Float32 := 1e39
		}
		"""
	ds := diag_lines(src)
	expect_true(ds.any(d => d.contains("MS3070: literal 128 is out of range for Int8")))?
	expect_true(
		ds.any(d => d.contains("MS3070: literal -129 is out of range for Int8"))
	)?
	expect_true(
		ds.any(
			d => d.contains(
				"MS3070: literal 3000000000 is out of range for Int32"
			)
		)
	)?
	expect_true(
		ds.any(
			d => d.contains(
				"MS3070: Float literal is outside finite binary32 range"
			)
		)
	)?

	src_hex := """
		export fn main() Int {
			x := 0xFFFF_FFFF_FFFF_FFFF
			return x
		}
		"""
	ds_hex := diag_lines(src_hex)
	expect_true(
		ds_hex.any(
			d => d.contains(
				"MS3070: Int literal is outside signed 64-bit range"
			)
		)
	)?

	src_u64 := """
		export fn main() Int {
			too_big UInt64 := 18446744073709551616
			negative UInt64 := -1
			mixed UInt64 := 5
			flipped := -mixed
			return 0
		}
		"""
	ds_u64 := diag_lines(src_u64)
	expect_true(
		ds_u64.any(
			d => d.contains(
				"MS3070: literal 18446744073709551616 is out of range for UInt64"
			)
		)
	)?
	expect_true(
		ds_u64.any(
			d => d.contains("MS3070: literal -1 is out of range for UInt64")
		)
	)?
	expect_true(
		ds_u64.any(d => d.contains("MS3000: unary - is not defined for UInt64"))
	)?
}

test "unary plus rejects non-numeric operands and unsigned constant subtraction reports overflow" {
	src_pos := """
		fn main() Void {
			items := [1]
			print(+ items)
		}
		"""
	ds_pos := diag_lines(src_pos)
	expect_true(
		ds_pos.any(
			d => d.contains(
				"MS3000: unary + requires a numeric operand, found List[Int]"
			)
		)
	)?

	src_sub := """
		fn main() Void {
			i UInt8 := 3 - 5
		}
		"""
	ds_sub := diag_lines(src_sub)
	expect_true(
		ds_sub.any(
			d => d.contains(
				"MS3000: 3 - 5 overflows UInt8 and always faults"
			)
		)
	)?
}
