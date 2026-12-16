// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	chacha20poly1305_open, chacha20poly1305_seal from "@std/crypto/chacha20poly1305.ms",
	open, seal from "@std/crypto/crypto.ms",
	expect_equal, expect_error from "@std/test/test.ms",
)

test "AEAD empty payloads authenticate and preserve short-input errors" {
	key := "01234567890123456789012345678901".to_bytes()
	nonce := "012345678901".to_bytes()
	empty := Bytes()
	aad := "header\u{0}data".to_bytes()
	aes := seal(key, nonce, empty, aad)?
	chacha := chacha20poly1305_seal(key, nonce, empty, aad)?
	expect_equal(aes.length(), 16)?
	expect_equal(chacha.length(), 16)?
	expect_equal(open(key, nonce, aes, aad)?, empty)?
	expect_equal(chacha20poly1305_open(key, nonce, chacha, aad)?, empty)?
	expect_equal(expect_error(open(key, nonce, aes, empty))?.kind, "EAUTH")?
	expect_equal(
		expect_error(chacha20poly1305_open(key, nonce, chacha, empty))?.kind, "EAUTH"
	)?
	expect_equal(expect_error(open(key, nonce, empty, aad))?.kind, "EAUTH")?
	expect_equal(
		expect_error(chacha20poly1305_open(key, nonce, empty, aad))?.kind, "EINVAL"
	)?
	expect_equal(expect_error(open(key, empty, aes, aad))?.kind, "EINVAL")?
	expect_equal(
		expect_error(chacha20poly1305_open(key, empty, chacha, aad))?.kind, "EINVAL"
	)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
