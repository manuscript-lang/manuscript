// Unit tests for the 7 test-debug/test compile-time unblock buckets:
// 1. Unary - / + on Decimal (msstd_decimal_negate)
// 2. String.normalize (1-arg and 2-arg with optional max_bytes Int?)
// 3. Int/UInt to_string_radix (signed and unsigned -> String?)
// 4. Hashable bound propagation on bounded generic type variables (Set[T], Map[K, V])
// 5. String.count (msrt_string_count)
// 6. Int64 min / UInt64 literal range coercion using the literal's own span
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

test "Decimal unary minus and plus, String.normalize, String.count, and to_string_radix type-check cleanly" {
	src := """
		fn demo(text String, n Int, u UInt64) Int! {
			a := -1.9d
			b := +1.9d
			c := -a
			_n1 := text.normalize("NFC")?
			_n2 := text.normalize("NFD", 16)?
			_n3 := text.normalize("NFKC", max_bytes: null)?
			_r1 := n.to_string_radix(16)
			_r2 := u.to_string_radix(2)
			_r3 := (-9223372036854775808).to_string_radix(10)
			return text.count("an") + (if c == b { 1 } else { 0 })
		}
	"""
	m := check_src(src)
	expect_equal(m.diags.length(), 0)?
}

test "bounded Hashable type variables satisfy Set[T] and Map[K, V] even after concrete instantiation" {
	src := """
		fn add_generic[T Hashable](var items Set[T], value T) Void {
			items.add(value)
		}

		fn map_keys[K Hashable, V](values Map[K, V]) Int {
			return values.length()
		}

		fn caller() Int {
			var s = Set[Int]()
			add_generic(s, 1)
			m := Map[String, Int]()
			return map_keys(m)
		}
	"""
	m := check_src(src)
	expect_equal(m.diags.length(), 0)?
}

test "UInt64 arithmetic and literals use the literal span and accept 9223372036854775808..=UInt64 max" {
	src := """
		fn take_u64(v UInt64) UInt64 => v

		fn ok_u64(word UInt64) UInt64 {
			a := word - 9223372036854775808
			b := word - 1
			c := take_u64(18446744073709551615)
			return a + b + c
		}
	"""
	m := check_src(src)
	expect_equal(m.diags.length(), 0)?

	bad := check_src(
		"fn bad_u64() Void {\n\ttoo_big UInt64 := 18446744073709551616\n\tneg UInt64 := -1\n}\n"
	)
	expect_true(
		bad.diags.any(
			d => (
				d
				.message
				.contains(
					"literal 18446744073709551616 is out of range for UInt64"
				)
			)
		)
	)?
	expect_true(
		bad.diags.any(
			d => d.message.contains("literal -1 is out of range for UInt64")
		)
	)?
}
