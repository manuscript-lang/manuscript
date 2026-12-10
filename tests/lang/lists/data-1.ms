// conform: tags=control-flow,faults,formatter,lists,maps,modules,optional,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/data-1.ms
import expect_equal from "@std/test/test.ms"

fn positives(values &List[Int]) List[Int] {
	var result = values.filter(value => value > 0)
	return result
}

test "dynamic mutable data and explicit copies" {
	expect_equal(positives([3, -1, 2]), [3, 2])?

	absent Int? := null
	void absent
	expect_equal([1].get_or(5, -1), -1)?

	var original = Map[String, Int]()
	original.add("a", 1)

	var updated = original.clone()
	updated.add("b", 2)
	updated.add("a", 3)
	expect_equal(original.get("a"), 1)?
	expect_equal(updated.get("a"), 3)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
