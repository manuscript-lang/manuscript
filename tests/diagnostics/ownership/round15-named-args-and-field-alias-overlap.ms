// conform: tags=ownership,var-parameters,tier-core
// conform: phase=check
// Regression tests for:
// 1. Named argument reordering must map through parameter indices in ownership checks.
// 2. Projected `var` arguments (`h.xs`) must reject same-call overlap with borrows of `h`.
// 3. Overlapping `var` field aliases (`var a = h.xs; var b = h.xs`) must be rejected while
//    disjoint `var` field aliases (`var a = h.xs; var b = h.ys`) remain allowed.

type Holder {
	xs List[String]
	ys List[String]
}

fn evil(a Int, var dst &List[String], src &String) String {
	dst.clear()
	return src.clone()
}

fn pick(x &String, hold y &String) &String {
	return y
}

fn mutate_list(a Int, var dst &List[String]) Void {
	dst.clear()
}

fn poison(var xs &List[String], s &String) String {
	xs.clear()
	return s.clone()
}

fn touch_two(var a, b &List[String]) Void {
	a.append("a")
	b.append("b")
}

fn test_named_var_bypass() Void {
	var xs = ["hello " + "world"]
	s := xs.first()

	if s != null {
		out := evil(dst: xs, src: s, a: 0)
		print(s)
		void out
	}
}

fn test_reordered_named_var_bypass() Void {
	var xs = ["hello " + "world"]
	s := xs.first()

	if s != null {
		out := evil(src: s, dst: xs, a: 1)
		void out
	}
}

fn test_named_hold_escape() &String {
	local := "hello " + "world"
	return pick(y: local, x: "static")
}

fn test_named_imm_to_var(xs &List[String]) Void {
	mutate_list(dst: xs, a: 0)
}

fn test_projected_var_overlap() Void {
	var h = Holder(xs: ["hello " + "world"], ys: ["ok"])
	s := h.xs.first()

	if s != null {
		out := poison(h.xs, s)
		void out
	}
}

fn test_overlapping_var_field_aliases() Void {
	var h = Holder(xs: ["a"], ys: ["b"])

	// Disjoint field aliases are allowed.
	var ok_a = h.xs
	var ok_b = h.ys
	touch_two(ok_a, ok_b)

	// Overlapping field aliases must be rejected.
	var bad_a = h.xs
	var bad_b = h.xs
	touch_two(bad_a, bad_b)
}
// expect-error: MS3000 42:16 cannot mutate `xs` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 53:16 argument overlaps with mutated `xs` in the same call; avoid borrowing and mutating `xs` together
// expect-error: MS3000 60:5 returned borrow outlives its owner; return an owned value or borrow from a `hold` parameter
// expect-error: MS3000 64:5 cannot mutate or bind `var` to immutable borrow `xs`; declare `xs` as `var` or pass `var`
// expect-error: MS3000 72:16 argument overlaps with mutated `h` in the same call; avoid borrowing and mutating `h` together
// expect-error: MS3000 87:5 cannot borrow `h` mutably while another borrow is active (at 86:5); finish using the earlier borrow first
// expect-error: MS3000 88:5 argument overlaps with mutated `bad_a` in the same call; avoid borrowing and mutating `bad_a` together
// expect-error: MS3000 88:5 argument overlaps with mutated `bad_b` in the same call; avoid borrowing and mutating `bad_b` together
// expect-error: MS3000 87:5 cannot mutate `h` while a borrow of it is still live; finish using the borrow first, or clone before mutating
