// conform: tags=interpolation,match,modules,stdlib-path,stdlib-testing,testing,tier-io,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/stdlib/path.ms
import (
	basename_without, dirname, posix, windows from "@std/os/path.ms",
	expect_equal, expect_false from "@std/test/test.ms",
)

test "POSIX paths normalize resolve stem, extension and match without host access" {
	paths := posix()
	expect_equal(paths.normalize("/a/./b/../c"), "/a/c")?
	expect_equal(paths.join(["/a", "b", "c.txt"]), "/a/b/c.txt")?
	expect_equal((paths.relative("/a/b", "/a/c")?), "../c")?
	expect_equal((paths.resolve("/a", ["b", "../c"])?), "/a/c")?
	expect_equal(paths.stem("/a/file.tar.gz"), "file.tar")?
	expect_equal(paths.extension("/a/file.tar.gz"), ".gz")?
	expect_equal(paths.with_extension("/a/file.tar.gz", ".gz"), "/a/file.tar.gz")?
	expect_false(not (paths.matches_glob("src/main.ms", "src/*.ms")?))?
	expect_false((paths.matches_glob("src/main.go", "src/*.ms")?))?
}

test "Windows paths use explicit dialect on every platform" {
	paths := windows()
	expect_false(paths.separator() != "\\" or paths.delimiter() != ";")?
	expect_false(not paths.is_absolute("C:\\work\\file.txt"))?
	expect_equal(paths.basename("C:\\work\\file.txt"), "file.txt")?
	expect_equal(paths.normalize("C:\\a\\..\\b"), "C:\\b")?
	expect_equal((paths.relative("C:\\a", "C:\\b")?), "..\\b")?
}

test "module dirname and basename_without follow the host dialect" {
	expect_equal(dirname(""), ".")?
	expect_equal(basename_without("dir/file.txt", ".txt"), "file")?
	expect_equal(basename_without("dir/file.txt", ".md"), "file.txt")?
}

test "glob matching rejects NUL in the path as it does in the pattern" {
	invalid Bool! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(posix().matches_glob("a\u{0}b", "*"), invalid)?
	expect_equal(posix().matches_glob("ab", "*\u{0}"), invalid)?
}

test "POSIX resolution preserves resets separators and all input validation" {
	paths := posix()
	expect_equal((paths.resolve("/base/", ["a", "", "b/"])?), "/base/a/b")?
	expect_equal((paths.resolve("/base", ["a", "//root///", ".", "../é🙂", ""])?), "/é🙂")?
	expect_equal(
		(paths.resolve("/", ["", "////", "../", "", "é🙂//", "..", "a/"])?), "/a"
	)?
	expect_equal((paths.resolve("//", [])?), "/")?
	expect_equal((paths.resolve("/base/", ["", "", ""])?), "/base")?
	expect_equal((paths.resolve("/base/", ["/reset/", "", ""])?), "/reset")?
	expect_equal((paths.resolve("/base", ["a\\b"])?), "/base/a\\b")?

	invalid String! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(paths.resolve("relative", ["/absolute"]), invalid)?
	expect_equal(paths.resolve("/bad\u{0}", ["/absolute"]), invalid)?
	expect_equal(paths.resolve("/base", ["bad\u{0}", "/absolute"]), invalid)?
	expect_equal(paths.resolve("/base", ["/absolute", "bad\u{0}"]), invalid)?
}

test "POSIX resolution handles long relative tails and absolute resets" {
	paths := posix()
	var parts List[String] = []
	for unused in 0..512 {
		parts.append("segment")
	}
	expect_equal((paths.resolve("/base/", parts)?), f"/base/{parts.join("/")}")?
	parts.append("/reset/")
	expect_equal((paths.resolve("/base/", parts)?), "/reset")?

	var parents List[String] = []
	for unused in 0..512 {
		parents.append("a/..")
	}
	expect_equal((paths.resolve("/base/", parents)?), "/base")?
}

test "windows namespace prefixes join and normalize without doubled separators" {
	paths := windows()
	expect_equal(paths.join(["\\\\?\\", "x"]), "\\\\?\\x")?
	expect_equal(paths.join(["\\\\.\\", "pipe", "name"]), "\\\\.\\pipe\\name")?
	expect_equal(paths.normalize("\\\\?\\"), "\\\\?\\")?
	expect_equal(paths.normalize("\\\\?\\."), "\\\\?\\")?
	expect_equal(paths.normalize("\\\\?\\a"), "\\\\?\\a")?
	expect_equal(paths.normalize("\\\\?\\C:\\a\\..\\b"), "\\\\?\\C:\\b")?
}

test "windows UNC roots collapse repeated separators and need exactly two leading ones" {
	paths := windows()
	expect_equal(paths.normalize("\\\\srv\\\\share\\\\a"), "\\\\srv\\share\\a")?
	expect_equal(paths.join(["\\\\srv\\\\share", "/", "b"]), "\\\\srv\\share\\b")?
	expect_equal(paths.normalize("\\\\srv\\share\\\\"), "\\\\srv\\share\\")?

	// Three leading separators are a rooted path, not a UNC server.
	expect_equal(paths.normalize("\\\\\\srv\\share"), "\\srv\\share")?
	expect_equal(paths.root("\\\\\\srv\\share\\a.txt"), "\\")?
}
// expect-exit: 0
// expect-tests: passed=8 failed=0
