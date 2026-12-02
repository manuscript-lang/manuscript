import (
	expect_equal, expect_true from "@std/test/test.ms",

	Position, Range, apply_edit, line_starts, offset_at, position_at from "./text.ms",
	path_to_uri, uri_to_path from "./uri.ms",
)

test "positions count UTF-16 units" {
	source := "a\u{e9}\u{1d11e}b\nxy"
	starts := line_starts(source)

	// a (1) + e-acute (1) + clef (2 units, 4 bytes) put `b` at column 4, byte 7.
	expect_equal(position_at(source, starts, 7), Position(0, 4))?
	expect_equal(position_at(source, starts, 10), Position(1, 1))?
	expect_equal(offset_at(source, Position(0, 4), false) or -1, 7)?
	expect_equal(offset_at(source, Position(1, 2), false) or -1, 11)?
}

test "a position inside a surrogate pair or past the line is refused unless clamped" {
	source := "\u{1d11e}x\nyy"
	expect_true(offset_at(source, Position(0, 1), false) == null)?
	expect_true(offset_at(source, Position(0, 9), false) == null)?
	expect_equal(offset_at(source, Position(0, 9), true) or -1, 5)?
	expect_equal(offset_at(source, Position(5, 0), true) or -1, 8)?
}

test "an edit replaces the range and a reversed range is refused" {
	source := "fn main() Void {\n\tx := 1\n}\n"
	edit := apply_edit(source, Range(Position(1, 1), Position(1, 7)), "print(2)")
	expect_equal(edit or "", "fn main() Void {\n\tprint(2)\n}\n")?
	expect_true(apply_edit(source, Range(Position(1, 3), Position(1, 1)), "") == null)?
}

test "file URIs decode and encode" {
	expect_equal(uri_to_path("file:///tmp/a%20b/c.ms") or "", "/tmp/a b/c.ms")?
	expect_equal(uri_to_path("file:///D:/dir/x.ms") or "", "D:/dir/x.ms")?
	expect_true(uri_to_path("manuscript-stdlib:///core.ms") == null)?
	expect_equal(path_to_uri("/tmp/a b/c.ms"), "file:///tmp/a%20b/c.ms")?
}
