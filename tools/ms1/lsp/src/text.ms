// UTF-16 positions over UTF-8 text, and the edits editors send. Port of
import Bytes from "@std/bytes.ms"

// src/lsp/lsp_text.c: text may be malformed, and an invalid byte counts as one UTF-16
// unit.

export type Position {
	line, character Int
}

export type Range {
	start, end Position
}

// The byte size of the rune that starts with lead byte `b`; an invalid lead is one
// byte.
fn rune_size(b UInt8) Int {
	if b >= 240 and b <= 244 { return 4 }
	if b >= 224 and b <= 239 { return 3 }
	if b >= 194 and b <= 223 { return 2 }

	return 1
}

// The UTF-16 units of the rune at `at` of `bytes`, and its size in bytes.
fn rune_width(bytes &Bytes, at Int) Position {
	size := rune_size(bytes.get(at.to_uint64_wrapping()))
	if at + size > bytes.length().to_int_wrapping() { return Position(1, 1) }
	if size == 4 { return Position(2, 4) }

	return Position(1, size)
}

// The UTF-16 length of `source[start, end)`.
fn utf16_length(source &String, start, end Int) Int {
	bytes := source.view_bytes()
	var length = 0
	var at = start

	while at < end {
		step := rune_width(bytes, at)
		length += step.line
		at += step.character
	}

	return length
}

// The line start offsets of `source`.
export fn line_starts(source &String) List[Int] {
	bytes := source.view_bytes()
	var starts = [0]
	for i in 0..bytes.length().to_int_wrapping() {
		if bytes.get(i.to_uint64_wrapping()) == 10 { starts.append(i + 1) }
	}
	return starts
}

// The range of bytes `start` to `end` of `source`.
export fn range_between(
	source &String, starts &List[Int], start, end Int
) Range => Range(position_at(source, starts, start), position_at(source, starts, end))

// The position of byte `offset` of `source`; an offset past the end is the end.
export fn position_at(source &String, starts &List[Int], offset Int) Position {
	at := if offset > source.view_bytes().length().to_int_wrapping() {
		source.view_bytes().length()
	} else {
		offset.to_uint64_wrapping()
	}
	var low = 0
	var high = starts.length()

	while high.to_int_wrapping() - low > 1 {
		mid := low + (high.to_int_wrapping() - low) / 2

		if starts[mid] <= at.to_int_wrapping() {
			low = mid
		} else {
			high = mid.to_uint64_wrapping()
		}
	}

	return Position(low, utf16_length(source, starts[low], at.to_int_wrapping()))
}

// The byte offset of `position` in `source`. With `clamp`, a line past the end is the
// end and a column past the line's end is the line's end; without it, such a position
// is `null`.
export fn offset_at(source &String, position &Position, clamp Bool) Int? {
	bytes := source.view_bytes()
	var at = 0

	for _line in 0..position.line {
		var found = -1
		var i = at

		while i < bytes.length().to_int_wrapping() {
			if bytes.get(i.to_uint64_wrapping()) == 10 {
				found = i
				break
			}

			i += 1
		}

		if found < 0 {
			if not clamp { return null }
			return bytes.length().to_int_wrapping()
		}

		at = found + 1
	}

	var column = 0

	while (
		at < bytes.length().to_int_wrapping()
		and bytes.get(at.to_uint64_wrapping()) != 10
		and bytes.get(at.to_uint64_wrapping()) != 13
	) {
		if column == position.character { return at }

		step := rune_width(bytes, at)
		column += step.line
		at += step.character
		if column > position.character { return null }
	}

	if column != position.character and not clamp { return null }

	return at
}

// `source` with `range` replaced by `text`, or `null` for a range that does not fit the text.
export fn apply_edit(source &String, range &Range, text &String) String? {
	start := offset_at(source, range.start, true)
	end := offset_at(source, range.end, true)
	if start == null or end == null or end < start { return null }

	return (
		source.slice(0, start.to_uint64_wrapping()) + text
		+ source.slice(end.to_uint64_wrapping(), source.view_bytes().length())
	)
}
