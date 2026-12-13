// conform: tags=diagnostics
// conform: phase=check
test "interruptible" {
	println("READY")
	while true {
		expect_equal(1, 1)?
	}
}

test "later" {
	fail("must not run")?
}
// expect-error: MS2001 4:5 unknown binding println; did you mean 'print'?
// expect-fix: 4:5-4:12 "print"
// expect-error: MS2001 6:9 unknown binding expect_equal; import expect_equal from "@std/test/test.ms"
// expect-fix: 1:1-1:1 "import expect_equal from \"@std/test/test.ms\"\n"
// expect-error: MS2001 11:5 unknown binding fail; import fail from "@std/test/test.ms"
// expect-fix: 1:1-1:1 "import fail from \"@std/test/test.ms\"\n"
