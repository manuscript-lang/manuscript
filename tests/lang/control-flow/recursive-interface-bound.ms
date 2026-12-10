// conform: tags=control-flow,generics,interfaces,modules,records,stdlib-testing,testing,tier-core,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/recursive-interface-bound.ms
import expect_equal from "@std/test/test.ms"

interface Compare[T] {
	fn compare(other &T) Int
}

fn compare[T Compare[T]](first &T, second &T) Int => first.compare(second)

type Key {
	value Int
}

fn Key.compare(other &Key) Int => self.value - other.value

test "interface bounds may reference their parameter" {
	expect_equal(compare(Key(7), Key(4)), 3)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
