// conform: tags=formatter,interpolation,modules,records,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/cl-03.ms
import expect_equal from "@std/test/test.ms"

type CustomerId {
	value String
}

type OrderId {
	value String
}

type Customer {
	id CustomerId
	name String
}

fn customer_name(customer &Customer) String {
	value := customer.id.value
	display_name := customer.name
	return f"{value}: {display_name}"
}

test "nominal record and nested binding" {
	customer := Customer(CustomerId("c1"), "Ada")
	expect_equal(customer_name(customer), "c1: Ada")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
