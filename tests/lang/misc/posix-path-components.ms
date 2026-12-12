// conform: tags=testing,tier-io
// conform: phase=test
import (
	posix from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",
)

test "POSIX extensions preserve basename and dotfile rules" {
	paths := posix()
	for input in ["", "/", "////", ".", "..", ".env", "dir/.env///"] {
		expect_equal(paths.extension(input), "")?
	}
	for input in ["...", "a.", "dir/a.///"] {
		expect_equal(paths.extension(input), ".")?
	}
	for input in [".env.local", "dir/.env.local///"] {
		expect_equal(paths.extension(input), ".local")?
	}
	expect_equal(paths.extension("a\\b.tar.gz"), ".gz")?
	expect_equal(paths.extension("目录/日付.文///"), ".文")?
}

test "POSIX components retain the original directory spelling" {
	paths := posix()
	spelling := "/a//日付.tar.gz///"
	expect_equal(paths.root(spelling), "/")?
	expect_equal(paths.basename(spelling), "日付.tar.gz")?
	expect_equal(paths.extension(spelling), ".gz")?
	expect_equal(paths.stem(spelling), "日付.tar")?
	expect_equal(paths.with_extension(spelling, ".zip"), "/a//日付.tar.zip")?

	slashes := "////"
	expect_equal(paths.root(slashes), "/")?
	expect_equal(paths.basename(slashes), "")?
	expect_equal(paths.extension(slashes), "")?
	expect_equal(paths.stem(slashes), "")?
}

test "POSIX normalization preserves parents and trailing separators" {
	paths := posix()
	expect_equal(paths.normalize(""), ".")?
	expect_equal(paths.normalize("////"), "/")?
	expect_equal(paths.normalize("a/../"), "./")?
	expect_equal(paths.normalize("/../../a/../"), "/")?
	expect_equal(paths.normalize("../../a/../b/"), "../../b/")?
	expect_equal(paths.normalize("/資料//a/../日付/"), "/資料/日付/")?
	expect_equal(paths.normalize("a\\b/./"), "a\\b/")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
