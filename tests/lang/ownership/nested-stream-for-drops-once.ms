// conform: tags=ownership,testing,tier-stdlib
// conform: phase=test
// Nested iteration over a fallible ReadStream and conditionally moved locals dropped on
// scope exit inside a loop must drop and close each value exactly once.
import (
	Bytes from "@std/bytes.ms",
	Closeable from "@std/core.ms",
	ReadStream, Source from "@std/io/io.ms",
	expect_equal from "@std/test/test.ms",
)

type ByteChunks {
	data Bytes
	size, at UInt
}

fn var ByteChunks.next() Bytes?! {
	if self.at >= self.data.length() { return ok(null) }

	var end = self.at + self.size
	if end > self.data.length() { end = self.data.length() }

	piece := self.data.slice(self.at, end)?
	self.at = end
	return ok(piece)
}

fn move ByteChunks.close() Void! {
	return ok()
}

fn byte_chunks(data Bytes, size UInt) ReadStream[Bytes] {
	return ReadStream[Bytes](ByteChunks(data, size, 0))
}

fn take_string(s String) UInt {
	return s.length()
}

test "nested ReadStream for-loops drop each yielded chunk once" {
	data := "the quick brown fox jumps over the lazy dog".to_bytes()
	sizes List[UInt] := [1, 3, 7, 100]
	var total UInt = 0
	for size in sizes {
		for chunk in byte_chunks(data.clone(), size) {
			total += chunk.length()
		}
	}
	expect_equal(total, data.length() * sizes.length())?
}

test "conditionally moved local reassigned and dropped in a loop drops once" {
	var total UInt = 0

	for i in 0..8 {
		var label = f"item-{i}-payload"
		if i % 2 == 0 {
			total += take_string(label)
		}
		label = f"final-{i}-payload"
		total += label.length()
	}

	expect_equal(total, 176)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
