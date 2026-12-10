// conform: tags=formatter,lists,modules,records,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/cl-04.ms
import expect_equal from "@std/test/test.ms"

fn difference(values &List[Int]) Int {
	first := values[0]
	second := values[1]
	return first - second
}

test "list binding" {
	expect_equal(difference([9, 4]), 5)?

	label := Label("ready").value
	expect_equal(label, "ready")?
}

type Label {
	value String
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
