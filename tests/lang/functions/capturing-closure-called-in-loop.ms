// conform: tags=functions,closures,perf,tier-core
// conform: phase=test
// conform: origin=opt closure: a closure that borrows its captures is marked, and calls still go to its body directly
import expect_equal from "@std/test/test.ms"

fn scaled(n Int) Int {
	k := 7
	f := fn(x Int) Int => x * k + 1
	var t = 0
	for i in 0..n {
		t += f(i) % 13
	}
	return t
}

fn two_captures(n Int) Int {
	base := 3
	scale := 2
	g := fn(x Int) Int => x * scale + base
	var t = 0
	for i in 0..n {
		t += g(i)
	}
	return t
}

test "a closure that captures a local runs its body in a loop" {
	expect_equal(scaled(5), 23)?
	expect_equal(scaled(0), 0)?
}

test "a closure with two captures runs its body in a loop" {
	expect_equal(two_captures(3), 3 + 5 + 7)?
}
