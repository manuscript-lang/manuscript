// conform: tags=formatter,scope-cleanup,testing,tier-core
// conform: phase=test,parse
// conform: origin=tests/e2e/unit_property_locations_test.go:13 TestDurationUnitPropertySourceFrames
test "positive unit overflow" {
	void (153722868).minutes()
}

test "negative unit overflow" {
	void (-153722868).minutes()
}

test "receiver fault comes first" {
	void (1 / ("".length().to_int() or 0)).minutes()
}

test "continues with valid units" {
	void (1).seconds()
}
// expect-exit: 1
// expect-tests: passed=0 failed=1 not_run=3
