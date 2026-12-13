// conform: tags=testing,tier-io
// conform: phase=test
import (
	posix, windows from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",
)

test "path suffix scans preserve Unicode component boundaries" {
	slashes := "/".repeat(8192)
	expect_equal(posix(f"é.txt{slashes}").basename(), "é.txt")?
	expect_equal(posix(f"é.txt{slashes}").basename_without(".txt"), "é")?
	expect_equal(posix(f"目录/é.txt{slashes}").extension(), ".txt")?
	expect_equal(posix(f"/目录/é.txt{slashes}").dirname().text, "/目录")?
	expect_equal(posix(slashes).basename(), "/")?
	expect_equal(posix(slashes).dirname().text, "/")?
}

test "UNC scans keep root spelling in root and read repeated separators in normalize" {
	slashes := "/".repeat(8192)
	root := f"//服务器/{slashes}共享/"
	spelling := f"{root}a/../文件.txt"
	expect_equal(windows(spelling).root(), "//服务器//")?
	expect_equal(windows(spelling).normalize().text, "\\\\服务器\\\\共享\\文件.txt")?

	// More than two leading separators make a rooted path, not a UNC server.
	expect_equal(windows(f"//{slashes}服务器/共享/").normalize().text, "\\服务器\\共享")?
	expect_equal(windows(slashes.clone()).join(["服务器/共享"]).text, "\\服务器\\共享")?
}

test "short path scans keep empty root and incomplete UNC rules" {
	expect_equal(windows("//server").normalize().text, "\\\\server")?
	expect_equal(windows("//server////").normalize().text, "\\\\server\\\\")?
	expect_equal(windows("///").normalize().text, "\\")?
	expect_equal(windows("//服务器/共享").normalize().text, "\\\\服务器\\共享")?
	expect_equal(posix("").basename(), ".")?
	expect_equal(posix("a.txt/").basename(), "a.txt")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
