// conform: tags=generics,modules,records,stdlib-testing,testing,tier-core,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/cl-09.ms
import expect_equal, expect_false from "@std/test/test.ms"

type Box[T] {
	value T
}

fn unwrap[T](hold box &Box[T]) &T {
	return box.value
}

fn same[T Equal](left &T, right &T) Bool {
	return left == right
}

test "generic argument inference" {
	box := Box[Int](6)
	expect_equal(unwrap(box), 6)?
	expect_equal(unwrap[Int](box), 6)?
	expect_false(not (same(6, 6)))?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
