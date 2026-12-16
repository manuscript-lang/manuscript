import (
	Bytes from "@std/bytes.ms",
	expect_equal from "@std/test/test.ms",

	bytes_basename, bytes_clean, bytes_dirname from "@std/internal/path/core.ms",
)

fn clean_temporary() Bytes {
	return bytes_clean(false, Bytes([47, 255, 47, 46, 47, 254, 47, 46, 46, 47, 253]))
}

test "path ranges preserve non UTF8 bytes and owned results" {
	raw := Bytes([47, 255, 47, 46, 47, 254, 47, 46, 46, 47, 253])
	expect_equal(bytes_basename(false, raw), Bytes([253]))?
	expect_equal(bytes_dirname(false, raw), Bytes([47, 255]))?
	expect_equal(clean_temporary(), Bytes([47, 255, 47, 253]))?
}

test "path ranges retain UNC mixed separators and parent folding" {
	expect_equal(
		bytes_clean(true, "\\\\server\\share/a/../b".view_bytes()),
		"//server/share/b".to_bytes()
	)?
	expect_equal(bytes_clean(true, "C:a/./b/../c".view_bytes()), "C:a/c".to_bytes())?
	expect_equal(bytes_clean(false, "../../a/../b".view_bytes()), "../../b".to_bytes())?
}
