// conform: tags=control-flow,formatter,generics,modules,mutation,scope-cleanup,stdlib-collections,stdlib-testing,testing,tier-stdlib,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/generic-specialization.ms
import expect_equal from "@std/test/test.ms"

fn ident[T](hold x &T) &T {
	return x
}

fn countdown[T](x &T, n Int) Int {
	if n == 0 {
		return 0
	}
	return 1 + countdown(x, n - 1)
}

fn twice[T](hold x &T) &T {
	return ident(ident(x))
}

fn depth() Int {
	return countdown("s", 5)
}

test "static specializations are reused across calls" {
	var acc = 0
	for i in 0..100 {
		acc += ident(i)
	}
	expect_equal(acc, 4950)?
	expect_equal(ident("a"), "a")?
}

test "recursive generics with static arguments" {
	expect_equal(depth(), 5)?
	expect_equal(countdown(1, 3), 3)?
}

test "generic calls with type-variable arguments still resolve" {
	expect_equal(twice(4), 4)?
	expect_equal(twice("b"), "b")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
