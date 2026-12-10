// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	HashAlgorithm, digest from "@std/crypto/crypto.ms",
	Crc64, Crc64Polynomial, crc64 from "@std/crypto/hash.ms",
	Adler32, Crc32, adler32, crc32 from "@std/data/checksum.ms",
	ReadStream, Source from "@std/io/io.ms",
	expect_equal, fail from "@std/test/test.ms",
)

// Hands out the chunks in order, then ends.
type Chunks {
	data Bytes
	size, at UInt
}

fn var Chunks.next() Bytes?! {
	if self.at >= self.data.length() { return ok(null) }

	var end = self.at + self.size
	if end > self.data.length() { end = self.data.length() }

	piece := self.data.slice(self.at, end)?
	self.at = end
	return ok(piece)
}

fn move Chunks.close() Void! {
	return ok()
}

fn chunked(data Bytes, size UInt) ReadStream[Bytes] {
	return ReadStream[Bytes](Chunks(data, size, 0))
}

test "stream checksums match the whole-value functions under every chunk size" {
	data := "123456789 and some more bytes to cross chunk boundaries".to_bytes()
	size_list List[UInt] := [1, 3, 8, 100]

	for size in size_list {
		var c32 = Crc32()
		var a32 = Adler32()
		var c64 = Crc64(polynomial: Crc64Polynomial.Ecma)

		for chunk in chunked(data.clone(), size) {
			c32.update(chunk)
			a32.update(chunk)
			c64.update(chunk)
		}

		expect_equal(c32.value(), crc32(data.clone()))?
		expect_equal(a32.value(), adler32(data.clone()))?
		expect_equal(c64.value(), crc64(Crc64Polynomial.Ecma, data.clone()))?
	}
}

test "digest of a stream matches the hasher" {
	data := "digest me in pieces".to_bytes()

	for algorithm in [
		HashAlgorithm.Md5, HashAlgorithm.Sha1, HashAlgorithm.Sha256,
		HashAlgorithm.Sha512
	] {
		size_list List[UInt] := [1, 4, 64]
		for size in size_list {
			if (
				(
					digest(chunked(data.clone(), size), algorithm)?
				) != algorithm.digest(data.clone())
			) {
				return fail(f"size {size}")
			}
		}
	}
}

test "an empty input has the empty checksum" {
	expect_equal(Crc32().value(), 0)?
	expect_equal(Adler32().value(), 1)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
