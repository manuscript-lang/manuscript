// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Counter {
	value Int
}

fn Counter.next(amount Int = 1) Counter => Counter(self.value + amount)

fn Counter.identity[T](hold value &T) &T => value

fn Counter.to_string(prefix &String) String => f"{prefix}{self.value}"

fn make(create fn() Int) Counter => Counter(create())

test "source chains keep callbacks, defaults and bound methods" {
	start := 3
	value := make(() => start).next().next(amount: 2).next().next()
	expect_equal(value.value, 8)?

	advance := value.next
	expect_equal(advance().value, 9)?
	expect_equal(value.identity(7), 7)?
	expect_equal(value.identity[String]("ok"), "ok")?
}

test "native arity fallback still selects the source method" {
	value := Counter(4)
	expect_equal(value.to_string("count="), "count=4")?
	expect_equal(value.to_string().is_empty(), false)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
