// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	HashAlgorithm, digest from "@std/crypto/crypto.ms",
	Crc64Polynomial, crc64, crc64_of from "@std/crypto/hash.ms",
	adler32, adler32_of, crc32, crc32_of from "@std/data/checksum.ms",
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

fn chunked(move data Bytes, size UInt) ReadStream[Bytes] {
	return ReadStream[Bytes](Chunks(data, size, 0))
}

test "stream checksums match the whole-value functions under every chunk size" {
	data := "123456789 and some more bytes to cross chunk boundaries".to_bytes()
	size_list List[UInt] := [1, 3, 8, 100]

	for size in size_list {
		expect_equal(crc32_of(chunked(data.clone(), size))?, crc32(data.clone()))?
		expect_equal(adler32_of(chunked(data.clone(), size))?, adler32(data.clone()))?
		expect_equal(
			crc64_of(chunked(data.clone(), size), Crc64Polynomial.Ecma)?,
			crc64(Crc64Polynomial.Ecma, data.clone())
		)?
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

test "an empty stream has the empty checksum" {
	expect_equal(crc32_of(chunked("".to_bytes(), 4))?, 0)?
	expect_equal(adler32_of(chunked("".to_bytes(), 4))?, 1)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
