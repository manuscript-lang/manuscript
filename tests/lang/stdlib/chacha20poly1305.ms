// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	chacha20,
	chacha20poly1305_open,
	chacha20poly1305_seal,
	poly1305 from "@std/crypto/chacha20poly1305.ms",
	hex_decode, hex_encode from "@std/data/encoding.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
)

fn bytes_of(hex &String) Bytes {
	return hex_decode(hex, null).get_or(Bytes([]))
}

key_hex := "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"
nonce_hex := "070000004041424344454647"
aad_hex := "50515253c0c1c2c3c4c5c6c7"
text := "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it."

test "Poly1305 matches the RFC 8439 vector" {
	sum := poly1305(
		bytes_of("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b"),
		"Cryptographic Forum Research Group".to_bytes()
	).get_or(Bytes([]))
	expect_equal(hex_encode(sum), "a8061dc1305136c6c22b8baf0c0127a9")?
}

test "ChaCha20-Poly1305 matches the RFC 8439 sealed message" {
	sealed := chacha20poly1305_seal(
		bytes_of(key_hex), bytes_of(nonce_hex), text.to_bytes(), bytes_of(aad_hex)
	).get_or(Bytes([]))
	expect_equal(
		hex_encode(sealed),
		"d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b61161ae10b594f09e26a7e902ecbd0600691",
	)?

	opened := chacha20poly1305_open(
		bytes_of(key_hex), bytes_of(nonce_hex), sealed, bytes_of(aad_hex)
	).get_or(Bytes([]))
	expect_equal(hex_encode(opened), hex_encode(text.to_bytes()))?
}

test "empty message seals to a bare tag" {
	sealed := chacha20poly1305_seal(
		bytes_of(key_hex), bytes_of(nonce_hex), Bytes([]), Bytes([])
	).get_or(Bytes([]))
	expect_equal(hex_encode(sealed), "a0784d7a4716f3feb4f64e7f4b39bf04")?
}

test "tampering and bad lengths are rejected" {
	var sealed = chacha20poly1305_seal(
		bytes_of(key_hex), bytes_of(nonce_hex), text.to_bytes(), bytes_of(aad_hex)
	).get_or(Bytes([]))
	expect_true(
		chacha20poly1305_open(
			bytes_of(key_hex), bytes_of(nonce_hex), sealed, Bytes([])
		).is_error()
	)?
	expect_true(
		chacha20poly1305_open(
			bytes_of(key_hex), bytes_of(nonce_hex), Bytes([1, 2]), Bytes([])
		).is_error()
	)?
	expect_true(
		chacha20poly1305_seal(
			Bytes([1]), bytes_of(nonce_hex), Bytes([]), Bytes([])
		).is_error()
	)?
	expect_true(chacha20(Bytes([1]), bytes_of(nonce_hex), 1, Bytes([])).is_error())?
}

test "authentication failures use EAUTH" {
	key := "01234567890123456789012345678901".to_bytes()
	nonce := "012345678901".to_bytes()
	sealed := chacha20poly1305_seal(key, nonce, Bytes([]), Bytes([]))?
	failure := expect_error(
		chacha20poly1305_open(key, nonce, sealed, "changed".to_bytes())
	)?
	expect_equal(failure.kind.clone() or "", "EAUTH")?
}

test "chacha20 rejects data past the 32-bit block counter" {
	key := "01234567890123456789012345678901".to_bytes()
	nonce := "012345678901".to_bytes()
	last UInt := 4294967295
	count_list List[UInt] := [0, 64]

	for count in count_list {
		data := ("a".repeat(count)).to_bytes()
		expect_equal(chacha20(key, nonce, last, data).is_error(), false)?
	}

	data65 := ("a".repeat(65)).to_bytes()
	expect_equal(chacha20(key, nonce, last, data65).is_error(), true)?

	data128 := ("a".repeat(128)).to_bytes()
	data129 := ("a".repeat(129)).to_bytes()
	expect_equal(chacha20(key, nonce, last - 1, data128).is_error(), false)?
	expect_equal(chacha20(key, nonce, last - 1, data129).is_error(), true)?
}

// expect-exit: 0
// expect-tests: passed=6 failed=0

test "a long message matches block by block encryption" {
	key := Bytes(
		[
			0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
			21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
		]
	)
	nonce := Bytes([0, 0, 0, 9, 0, 0, 0, 74, 0, 0, 0, 0])

	for length in [255, 256, 257, 511, 512, 1000, 1537] {
		size := length.to_uint64() or 0
		var plain = BytesBuilder()
		for i in 0..length {
			plain.append((i * 7 % 251).to_uint8() or 0)
		}

		data := plain.build()
		whole := chacha20(key, nonce, 3, data).get()
		var pieces = BytesBuilder()
		var at UInt = 0
		var counter UInt = 3

		while at < size {
			stop := (at + 64).min(size)
			pieces.append_bytes(
				chacha20(key, nonce, counter, data.view(at, stop)).get()
			)
			at = stop
			counter += 1
		}

		expect_equal(whole, pieces.build())?
	}
}
