// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_true from "@std/test/test.ms"

// A C `FILE*`: C owns it, so Manuscript never drops it.
extern type CFile

extern fn tmpfile() CFile

extern fn fputc(value Int32, file CFile) Int32

extern fn fclose(file CFile) Int32

type Holder {
	file CFile
}

test "a C handle in an extern type is passed back as is and never dropped" {
	file := tmpfile()
	expect_equal(fputc(65, file), 65)?
	expect_equal(fclose(file), 0)?
}

test "a C handle in a list, an optional and a field is never dropped" {
	var files = List[CFile]()
	files.append(tmpfile())
	files.append(tmpfile())

	held := Holder(tmpfile())
	maybe CFile? := tmpfile()
	expect_true(maybe != null)?
	expect_equal(fputc(66, held.file), 66)?
	for file in files {
		expect_equal(fclose(file), 0)?
	}
	expect_equal(fclose(held.file), 0)?
	if maybe != null { expect_equal(fclose(maybe), 0)? }
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
