// Checker tests for programs that import the real standard library (`Bytes`,
// `Decimal`), loaded the way `ms` loads it.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_source_with_std from "./check_with_std.ms",
	HK_LIST_LIT, HirModule from "@hir/hir.ms",
	has_normalized_slice_block from "@hir/slice_result_support.ms",
	TY_BYTES, TY_UINT8 from "@hir/types.ms",
)

fn messages(hir &HirModule) List[String] => hir.diags.map(d => d.message.clone())

test "emit_slice_result normalizes negative bounds for Bytes.slice" {
	src := """
		import Bytes from "@std/bytes.ms"

		fn f(hold buf Bytes) Bytes! {
			return buf.slice(-2, -1)
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(messages(hir), [])?
	expect_true(has_normalized_slice_block(hir))?
}

test "checks list mutators on field receivers and Bytes slice results" {
	src := """
		import Bytes from "@std/bytes.ms"

		type Box[T] {
			items List[T?] = []
		}

		fn var Box[T].take(at Int) T? {
			return self.items.replace(at, null)
		}

		fn tail(hold b Bytes) Bytes! {
			return b.slice(1, b.length())
		}

		fn main() Int {
			var box = Box[Int]()
			taken := box.take(0)
			rest := tail("abc".to_bytes())
			return if taken == null or rest.is_error() { 1 } else { 0 }
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(messages(hir), [])?
}

test "Bytes([]) takes an empty list literal" {
	src := """
		import Bytes from "@std/bytes.ms"

		fn empty() Bytes => Bytes([])
	"""
	hir := check_source_with_std(src)
	expect_equal(messages(hir), [])?
}

test "Bytes([...]) and List[UInt8] coerce list literal elements to UInt8" {
	src := """
		import Bytes from "@std/bytes.ms"

		fn make_bytes() Bytes => Bytes([1, 2, 255])
		fn make_u8s() List[UInt8] => [10, 20, 30]
	"""
	hir := check_source_with_std(src)
	expect_equal(messages(hir), [])?

	var bytes_lits = 0

	for n in 1..hir.tags.length().to_int_wrapping() {
		if hir.tags[n] == HK_LIST_LIT and hir.tys[n] == TY_BYTES {
			bytes_lits += 1

			ex := hir.lhs(n.to_uint32() or 0).to_int()
			cnt := hir.extra[ex].to_int()
			expect_equal(cnt, 3)?
			for k in 0..cnt {
				expect_equal(hir.ty(hir.extra[ex + 1 + k]), TY_UINT8)?
			}
		}
	}

	expect_equal(bytes_lits, 1)?
}

test "Decimal unary minus and plus, String.normalize, String.count, and to_string_radix type-check cleanly" {
	src := """
		import Decimal from "@std/math/decimal.ms"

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
			return ok(text.count("an") + (if c == b { 1 } else { 0 }))
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(messages(hir), [])?
}

test "BytesBuilder.build() is Bytes" {
	src := """
		import Bytes, BytesBuilder from "@std/bytes.ms"

		fn built() Bytes {
			var b = BytesBuilder()
			b.append(1)
			return b.build()
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(messages(hir), [])?
}
