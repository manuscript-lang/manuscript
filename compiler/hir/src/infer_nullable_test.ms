// Tests for generic type-argument widening between T, T?, and null.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	TY_STRING, make_nullable_ty from "./types.ms",
	parse from "@syntax/parser.ms",
)

test "generic inference widens T and T? or null to T? across argument orders" {
	src := """
		fn same[T](actual, expected T) T => actual

		fn check_all(maybe_s String?) Void {
			a := same("a", maybe_s)
			b := same(maybe_s, "a")
			c := same(maybe_s, null)
			d := same(null, maybe_s)
			e := same(null, "a")
			f := same("a", null)
			void a
			void b
			void c
			void d
			void e
			void f
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// Every call above should resolve to the single monomorphized instance
	// same[String?].
	mono := hir.funcs.filter(f => f.name.contains("same__M"))
	expect_equal(mono.length(), 1)?
	expect_equal(mono[0].ret_type, make_nullable_ty(TY_STRING))?
}

test "generic T? parameter with null does not widen T to T? and rejects bare null alone" {
	src := """
		fn fallback_val[T](value T?, fallback T) T => value or fallback

		fn check_opt() String => fallback_val(null, "a")
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	mono := hir.funcs.find(f => f.name.contains("fallback_val__M"))
	expect_true(mono != null)?
	if mono != null {
		expect_equal(mono.ret_type, TY_STRING)?
	}

	uninferable := """
		fn only_opt[T](value T?) T? => value

		fn call_null() Void {
			x := only_opt(null)
			void x
		}
	"""
	hir_err := check_ast(parse(0, uninferable))
	expect_true(hir_err.diags.any(d => d.code == "MS3080"))?
}

test "generic inference does not widen unrelated nullable types" {
	src := """
		fn same[T](actual, expected T) T => actual

		fn bad(maybe_i Int?) Void {
			void same("a", maybe_i)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_true(not hir.diags.is_empty())?
}
