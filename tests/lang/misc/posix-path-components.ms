// conform: tags=testing,tier-io
// conform: phase=test
import (
	posix from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",
)

test "POSIX extensions preserve basename and dotfile rules" {
	for input in ["", "/", "////", ".", "..", ".env", "dir/.env///"] {
		expect_equal(posix(input).extension(), "")?
	}
	for input in ["...", "a.", "dir/a.///"] {
		expect_equal(posix(input).extension(), ".")?
	}
	for input in [".env.local", "dir/.env.local///"] {
		expect_equal(posix(input).extension(), ".local")?
	}
	expect_equal(posix("a\\b.tar.gz").extension(), ".gz")?
	expect_equal(posix("目录/日付.文///").extension(), ".文")?
}

test "POSIX components retain the original directory spelling" {
	spelling := "/a//日付.tar.gz///"
	expect_equal(posix(spelling).root(), "/")?
	expect_equal(posix(spelling).basename(), "日付.tar.gz")?
	expect_equal(posix(spelling).extension(), ".gz")?
	expect_equal(posix(spelling).stem(), "日付.tar")?
	expect_equal(posix(spelling).with_extension(".zip").text, "/a//日付.tar.zip")?

	slashes := "////"
	expect_equal(posix(slashes).root(), "/")?
	expect_equal(posix(slashes).basename(), "")?
	expect_equal(posix(slashes).extension(), "")?
	expect_equal(posix(slashes).stem(), "")?
}

test "POSIX normalization preserves parents and trailing separators" {
	expect_equal(posix("").normalize().text, ".")?
	expect_equal(posix("////").normalize().text, "/")?
	expect_equal(posix("a/../").normalize().text, "./")?
	expect_equal(posix("/../../a/../").normalize().text, "/")?
	expect_equal(posix("../../a/../b/").normalize().text, "../../b/")?
	expect_equal(posix("/資料//a/../日付/").normalize().text, "/資料/日付/")?
	expect_equal(posix("a\\b/./").normalize().text, "a\\b/")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
