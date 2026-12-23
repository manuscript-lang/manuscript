// conform: tags=ownership,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Holder {
	s &String
}

type Pair {
	xs List[String]
	ys List[String]
}

fn stash_bool(var h &Holder, hold s &String) Bool {
	h = Holder(s: s)
	return true
}

fn stash_void(var h &Holder, hold s &String) Void {
	h = Holder(s: s)
}

fn push_both(var a, b &List[String]) Void {
	a.append("x")
	b.append("y")
}

test "opt_bytetake does not consume a string whose view was stashed by an earlier scalar call" {
	var h = Holder(s: "init")
	owned := "hello " + "world " + "1234567890"
	ok := stash_bool(h, owned)
	expect_equal(ok, true)?

	replaced := owned.replace(
		"hello", "a much longer replacement string that reallocates"
	)
	expect_equal(h.s, "hello world 1234567890")?
	expect_equal(
		replaced, "a much longer replacement string that reallocates world 1234567890"
	)?
}

test "opt_clone_peephole preserves clone whose view was stashed into a var slot" {
	var h = Holder(s: "init")
	a := "alpha " + "beta " + "gamma " + "delta"
	v := a.clone()
	stash_void(h, v)
	expect_equal(a, "alpha beta gamma delta")?
	expect_equal(h.s, "alpha beta gamma delta")?
}

test "disjoint var field aliases remain usable together" {
	var p = Pair(xs: ["1"], ys: ["2"])
	var a = p.xs
	var b = p.ys
	push_both(a, b)
	expect_equal(p.xs, ["1", "x"])?
	expect_equal(p.ys, ["2", "y"])?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
