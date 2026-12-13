// conform: tags=interpolation,match,modules,stdlib-path,stdlib-testing,testing,tier-io,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/stdlib/path.ms
import (
	create_directory, exists, read_file, remove, temporary,
	write_file from "@std/os/fs.ms",
	Path, path, posix, windows from "@std/os/path.ms",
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

test "POSIX resolution preserves resets separators and all input validation" {
	expect_equal((posix("/base/").resolve(["a", "", "b/"])?).text, "/base/a/b")?
	expect_equal(
		(posix("/base").resolve(["a", "//root///", ".", "../é🙂", ""])?).text, "/é🙂"
	)?
	expect_equal(
		(posix("/").resolve(["", "////", "../", "", "é🙂//", "..", "a/"])?).text, "/a"
	)?
	expect_equal((posix("//").resolve([])?).text, "/")?
	expect_equal((posix("/base/").resolve(["", "", ""])?).text, "/base")?
	expect_equal((posix("/base/").resolve(["/reset/", "", ""])?).text, "/reset")?
	expect_equal((posix("/base").resolve(["a\\b"])?).text, "/base/a\\b")?

	invalid Path! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(posix("relative").resolve(["/absolute"]), invalid)?
	expect_equal(posix("/bad\u{0}").resolve(["/absolute"]), invalid)?
	expect_equal(posix("/base").resolve(["bad\u{0}", "/absolute"]), invalid)?
	expect_equal(posix("/base").resolve(["/absolute", "bad\u{0}"]), invalid)?
}

test "POSIX resolution handles long relative tails and absolute resets" {
	var parts List[String] = []
	for unused in 0..512 {
		parts.append("segment")
	}
	expect_equal((posix("/base/").resolve(parts)?).text, f"/base/{parts.join("/")}")?
	parts.append("/reset/")
	expect_equal((posix("/base/").resolve(parts)?).text, "/reset")?

	var parents List[String] = []
	for unused in 0..512 {
		parents.append("a/..")
	}
	expect_equal((posix("/base/").resolve(parents)?).text, "/base")?
}

test "windows namespace prefixes join and normalize without doubled separators" {
	expect_equal(windows("\\\\?\\").join(["x"]).text, "\\\\?\\x")?
	expect_equal(windows("\\\\.\\").join(["pipe", "name"]).text, "\\\\.\\pipe\\name")?
	expect_equal(windows("\\\\?\\").normalize().text, "\\\\?\\")?
	expect_equal(windows("\\\\?\\.").normalize().text, "\\\\?\\.")?
	expect_equal(windows("\\\\?\\a").normalize().text, "\\\\?\\a")?
	expect_equal(windows("\\\\?\\C:\\a\\..\\b").normalize().text, "\\\\?\\C:\\b")?
}

test "windows UNC roots read repeated separators between elements and need exactly two leading ones" {
	expect_equal(
		windows("\\\\srv\\\\share\\\\a").normalize().text, "\\\\srv\\\\share\\a"
	)?
	expect_equal(windows("\\\\srv\\\\share").join(["/", "b"]).text, "\\\\srv\\\\b")?
	expect_equal(windows("\\\\srv\\share\\\\").normalize().text, "\\\\srv\\share\\")?

	// Three leading separators are a rooted path, not a UNC server.
	expect_equal(windows("\\\\\\srv\\share").normalize().text, "\\srv\\share")?
	expect_equal(windows("\\\\\\srv\\share\\a.txt").root(), "\\")?
}

test "filesystem functions accept a Path as well as text" {
	dir := temporary("path-like")?
	file := path(dir.path()).join(["sub", "note.txt"])
	create_directory(file.dirname())?
	write_file(file, "from a path").wait()?
	expect_equal(read_file(file.text).wait()?.decode_utf8(), "from a path")?
	expect_equal(read_file(file).wait()?.decode_utf8(), "from a path")?
	expect_false(not exists(file)?)?
	remove(file)?
}

// expect-exit: 0
// expect-tests: passed=9 failed=0

test "paths follow Rust Path rules: absolute parts replace, trailing separators drop" {
	expect_equal(posix("a").join(["/x", "y"]).text, "/x/y")?
	expect_equal(posix("a/").join(["x/"]).text, "a/x")?
	expect_equal(posix("a/./b").dirname().text, "a")?
	expect_equal(posix("/").basename(), "/")?
	expect_equal(posix("").join([]).text, ".")?
	expect_equal((posix("/a/b").relative(posix("/a/b"))?).text, ".")?
	expect_equal(posix("a/b/").with_extension("md").text, "a/b.md")?
	expect_equal(windows("C:\\a").join(["D:\\b"]).text, "D:\\b")?
	expect_equal(windows("\\a").is_absolute(), false)?
	expect_equal(windows("C:\\a").is_absolute(), true)?
}
