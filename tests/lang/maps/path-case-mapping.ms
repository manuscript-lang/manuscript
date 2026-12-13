// conform: tags=testing,tier-io
// conform: phase=test
import (
	posix, windows from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",
)

test "Windows relative paths retain scalar lowercase comparisons" {
	expect_equal((windows("C:/ΟΣ").relative(windows("C:/οσ"))?).text, ".")?
	expect_equal((windows("C:/ΟΣ/a").relative(windows("C:/οσ/b"))?).text, "..\\b")?
	expect_equal(
		(windows("C:/AΣ.TXT/a").relative(windows("C:/aσ.txt/b"))?).text, "..\\b"
	)?
	expect_equal((windows("C:/AΣ́/a").relative(windows("C:/aσ́/b"))?).text, "..\\b")?
	expect_equal(
		(windows("C:/ΟΣ/a").relative(windows("C:/ος/b"))?).text, "..\\..\\ος\\b"
	)?
	expect_equal((windows("C:/İ/a").relative(windows("C:/i̇/b"))?).text, "..\\b")?
	expect_equal((windows("C:/Alpha/a").relative(windows("c:/alpha/b"))?).text, "..\\b")?
}

test "Windows UNC roots retain scalar lowercase comparisons" {
	expect_equal(
		(windows("//ΟΣ/share/a").relative(windows("//οσ/share/b"))?).text, "..\\b"
	)?
	expect_equal(
		(windows("//host/ΟΣ/a").relative(windows("//host/οσ/b"))?).text, "..\\b"
	)?
	expect_equal(
		windows("//ΟΣ/share/base").resolve(["//οσ/share/child"])?.text,
		"\\\\οσ\\share\\child"
	)?
}

test "POSIX path comparison remains case sensitive" {
	expect_equal((posix("/ΟΣ").relative(posix("/οσ"))?).text, "../οσ")?
	expect_equal((posix("/ΟΣ").relative(posix("/ος"))?).text, "../ος")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
