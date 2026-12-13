// conform: tags=control-flow,diagnostics,formatter,testing,tier-core,try-result
// conform: phase=check,parse
// conform: origin=tests/e2e/test_fixture_test.go:196 TestCLITestFixtureInterruptCleansUp
test "interruptible" {
	println("READY")
	while true {
		expect_equal(1, 1)?
	}
}

test "later" {
	fail("must not run")?
}
// expect-error: MS2001 5:5 unknown binding println; did you mean 'print'?
// expect-fix: 5:5-5:12 "print"
// expect-error: MS2001 7:9 unknown binding expect_equal; import expect_equal from "@std/test/test.ms"
// expect-fix: 1:1-1:1 "import expect_equal from \"@std/test/test.ms\"\n"
// expect-error: MS2001 12:5 unknown binding fail; import fail from "@std/test/test.ms"
// expect-fix: 1:1-1:1 "import fail from \"@std/test/test.ms\"\n"
