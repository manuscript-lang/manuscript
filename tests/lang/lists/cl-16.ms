// conform: tags=faults,generics,lists,modules,optional,records,stdlib-errors,stdlib-testing,strings,testing,tier-stdlib,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/cl-16.ms
import expect_equal, expect_false from "@std/test/test.ms"

type Input {
	names List[String?]
}

fn outcome_value(move outcome Int!Error) Int {
	return outcome.get_or(-1)
}

test "data constructor context" {
	void Input([null, "Ada"])
	success Int!Error := ok(3)
	failure Int!Error := error(Error("unavailable"))
	absent Int? := null
	void absent
	nested List[List[Int]] := [[], [1]]
	void nested
	expect_equal(outcome_value(success.clone()), 3)?
	expect_equal(outcome_value(failure), -1)?
}

type Box[T] {
	value T
}

type Request {
	box Box[Int?]
}

fn select[T](hold first T, second T) &T {
	return first
}

test "nested constructor arguments receive inferred context" {
	request := Request(Box(null))
	provided Int? := 3
	selected := select(Box(null), Box(provided))
	expect_false(not (selected.value == null))?
	expect_false(not (request.box.value == null))?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
