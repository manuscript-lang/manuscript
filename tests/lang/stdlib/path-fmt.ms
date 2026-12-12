// conform: tags=formatter,interpolation,match,modules,parser,stdlib-path,stdlib-testing,testing,tier-io,try-result
// conform: phase=parse
// conform: origin=tests/e2e/testdata/stdlib/path.ms
import (
	path, posix, windows from "@std/os/path.ms",
	expect_equal, expect_false from "@std/test/test.ms",
)

test "POSIX paths normalize resolve stem, extension and match without host access" {
	expect_equal(posix("/a/./b/../c").normalize().text, "/a/c")?
	expect_equal(posix("/a").join(["b", "c.txt"]).text, "/a/b/c.txt")?
	expect_equal((posix("/a/b").relative(posix("/a/c"))?).text, "../c")?
	expect_equal((posix("/a").resolve(["b", "../c"])?).text, "/a/c")?
	expect_equal(posix("/a/file.tar.gz").stem(), "file.tar")?
	expect_equal(posix("/a/file.tar.gz").extension(), ".gz")?
	expect_equal(posix("/a/file.tar.gz").with_extension(".gz").text, "/a/file.tar.gz")?
	expect_false(not (posix("src/main.ms").matches_glob("src/*.ms")?))?
	expect_false((posix("src/main.go").matches_glob("src/*.ms")?))?
}

test "Windows paths use explicit dialect on every platform" {
	expect_false(windows("").separator() != "\\" or windows("").delimiter() != ";")?
	expect_false(not windows("C:\\work\\file.txt").is_absolute())?
	expect_equal(windows("C:\\work\\file.txt").basename(), "file.txt")?
	expect_equal(windows("C:\\a\\..\\b").normalize().text, "C:\\b")?
	expect_equal((windows("C:\\a").relative(windows("C:\\b"))?).text, "..\\b")?
}

test "module dirname and basename_without follow the host dialect" {
	expect_equal(path("").dirname().text, ".")?
	expect_equal(path("dir/file.txt").basename_without(".txt"), "file")?
	expect_equal(path("dir/file.txt").basename_without(".md"), "file.txt")?
}

test "glob matching rejects NUL in the path as it does in the pattern" {
	invalid Bool! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(posix("a\u{0}b").matches_glob("*"), invalid)?
	expect_equal(posix("ab").matches_glob("*\u{0}"), invalid)?
}
// expect-format: unchanged
