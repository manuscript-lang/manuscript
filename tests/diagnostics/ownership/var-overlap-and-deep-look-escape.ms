// conform: tags=ownership,var-parameters,tier-core
// conform: phase=check
// Regression tests for:
// 1. Overlapping `var` / borrowed call arguments (prevents LLVM noalias UB and UAF).
// 2. Deeply nested (>8 levels) look-record borrow-escape detection.

type Pair {
	a Int
	b Int
}

fn bump(var a &Int, var b &Int) Void {
	a += 1
	b += 1
}

fn add_val(var a &Int, delta Int) Void {
	a += delta
}

fn append_str(var dst &String, src &String) Void {
	dst += src
}

fn test_var_overlap() Void {
	var x = 0
	// Copyable scalar passed as plain value alongside `var` is fine.
	add_val(x, x)
	// Same variable passed to two `var` parameters must be rejected.
	bump(x, x)

	var p = Pair(a: 1, b: 2)
	// Disjoint fields of one record are fine.
	bump(p.a, p.b)
	// Overlapping projected `var` fields must be rejected.
	bump(p.a, p.a)

	var s = "hello"
	// Mutating and borrowing the same non-copy binding in one call must be rejected.
	append_str(s, s)
}

type W0 {
	s &String
}
type W1 {
	w W0
}
type W2 {
	w W1
}
type W3 {
	w W2
}
type W4 {
	w W3
}
type W5 {
	w W4
}
type W6 {
	w W5
}
type W7 {
	w W6
}
type W8 {
	w W7
}
type W9 {
	w W8
}

fn escape_deep_look() W9 {
	local := "hello " + "world"
	return W9(
		w: W8(w: W7(w: W6(w: W5(w: W4(w: W3(w: W2(w: W1(w: W0(s: local)))))))))
	)
}
// expect-error: MS3000 30:5 argument overlaps with mutated `x` in the same call; avoid borrowing and mutating `x` together
// expect-error: MS3000 36:5 argument overlaps with mutated `p` in the same call; avoid borrowing and mutating `p` together
// expect-error: MS3000 40:5 argument overlaps with mutated `s` in the same call; avoid borrowing and mutating `s` together
// expect-error: MS3000 76:5 returned borrow outlives its owner; return an owned value or borrow from a `hold` parameter
