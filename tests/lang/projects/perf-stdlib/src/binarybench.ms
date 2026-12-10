import (
	BytesBuilder from "@std/bytes.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	base64_decode, base64_encode, hex_encode from "@std/data/encoding.ms",

	bench, words from "./harness.ms",
)

export fn bench_binary() Void {
	blob := words(20000).join(",").to_bytes()
	bench(
		"encoding.base64_encode",
		blob.length(),
		fn() Int => return base64_encode(blob).length()
	)

	b64 := base64_encode(blob)

	bench(
		"encoding.base64_decode",
		blob.length(),
		fn() Int {
			if b := base64_decode(b64) {
				return b.length()
			} return 0
		}
	)

	bench(
		"encoding.hex_encode",
		blob.length(),
		fn() Int => return hex_encode(blob).length()
	)
	bench(
		"crypto.sha256",
		blob.length(),
		fn() Int => return (HashAlgorithm.Sha256.digest(blob).length())
	)

	bench(
		"bytes.builder",
		100000,
		fn() Int {
			var bb = BytesBuilder()
			for j in 0..100000 {
				bb.append(j % 256)
			} return bb.build().length()
		}
	)
}
