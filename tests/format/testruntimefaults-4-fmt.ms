// conform: tags=formatter,parser,testing,tier-core
// conform: phase=parse
// conform: origin=tests/e2e/e2e_test.go:70 TestRuntimeFaults
fn divide(value, divisor Int) Int {
	return value / divisor
}

test "fault" {
	void divide(value: 3, divisor: 0)
}
// expect-format: unchanged
