// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Curve,
	HashAlgorithm,
	aes_cbc_decrypt,
	aes_cbc_encrypt,
	aes_ctr,
	constant_time_equal,
	ec_generate,
	ecdh_shared_secret,
	ecdsa_sign,
	ecdsa_verify,
	open,
	public_key,
	public_key_der,
	rsa_decrypt,
	rsa_encrypt,
	rsa_generate,
	rsa_sign,
	rsa_sign_pss,
	rsa_verify,
	rsa_verify_pss,
	seal,
	sign,
	verify from "@std/crypto/crypto.ms",
	hex_decode, hex_encode from "@std/data/encoding.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

test "crypto known SHA256 HMAC and PBKDF2 vectors" {
	expect_false(
		(
			hex_encode(
				HashAlgorithm.Sha256.digest("abc".to_bytes())
			) != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
		)
	)?
	expect_false(
		(
			HashAlgorithm.Sha384.digest("abc".to_bytes()).length() != 48
			or HashAlgorithm.Sha512.digest("abc".to_bytes()).length() != 64
		)
	)?

	mac := HashAlgorithm.Sha256.hmac(
		"key".to_bytes(), "The quick brown fox jumps over the lazy dog".to_bytes()
	)?
	expect_false(
		(
			hex_encode(
				mac
			) != "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"
		)
	)?

	derived := HashAlgorithm.Sha256.derive_key(
		"password".to_bytes(), "salt".to_bytes(), 1, 32
	)?
	expect_false(
		(
			hex_encode(
				derived
			) != "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"
		)
	)?
}

test "authenticated encryption detects wrong associated data" {
	key := "01234567890123456789012345678901".to_bytes()
	nonce := "012345678901".to_bytes()
	encrypted := seal(key, nonce, "secret".to_bytes(), "header".to_bytes())?
	expect_equal(
		(open(key, nonce, encrypted, "header".to_bytes())?), "secret".to_bytes()
	)?

	failed Bytes! := error(Error("authentication failed", kind: "EAUTH"))
	expect_equal(open(key, nonce, encrypted, "changed".to_bytes()), failed)?

	invalid Bytes! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(seal("short".to_bytes(), nonce, "".to_bytes(), "".to_bytes()), invalid)?
}

test "Ed25519 signatures verify only the signed data" {
	seed := "01234567890123456789012345678901".to_bytes()
	key := public_key(seed)?
	signature := sign(seed, "message".to_bytes())?
	expect_false(not verify(key, "message".to_bytes(), signature))?
	expect_false(verify(key, "changed".to_bytes(), signature))?
	expect_false(not constant_time_equal(seed, seed.clone()))?
	expect_false(constant_time_equal(seed, "short".to_bytes()))?
}

test "additional hash algorithms match published vectors" {
	abc := "abc".to_bytes()
	expect_equal(
		hex_encode(HashAlgorithm.Md5.digest(abc)), "900150983cd24fb0d6963f7d28e17f72"
	)?
	expect_equal(
		hex_encode(HashAlgorithm.Sha1.digest(abc)),
		"a9993e364706816aba3e25717850c26c9cd0d89d"
	)?
	expect_equal(
		hex_encode(HashAlgorithm.Sha224.digest(abc)),
		"23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7"
	)?
	expect_equal(
		hex_encode(HashAlgorithm.Sha3_256.digest(abc)),
		"3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532"
	)?
	expect_equal(HashAlgorithm.Sha3_384.digest(abc).length(), 48)?
	expect_equal(HashAlgorithm.Sha3_512.digest(abc).length(), 64)?
}

test "key derivation supports PBKDF2 and HKDF across hashes" {
	pbkdf2 := HashAlgorithm.Sha1.derive_key(
		"password".to_bytes(), "salt".to_bytes(), 1, 20
	)?
	expect_equal(hex_encode(pbkdf2), "0c60c80f961f0e71f3a9b524af6012062fe037a6")?

	secret := hex_decode("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b")?
	salt := hex_decode("000102030405060708090a0b0c")?
	info := hex_decode("f0f1f2f3f4f5f6f7f8f9")?
	okm := HashAlgorithm.Sha256.hkdf(secret, salt, info, 42)?
	expect_equal(
		hex_encode(okm),
		"3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
	)?

	invalid Bytes! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(HashAlgorithm.Sha256.hkdf(secret, salt, info, 255 * 32 + 1), invalid)?
	expect_equal(HashAlgorithm.Sha256.derive_key(secret, salt, 0, 16), invalid)?
}

test "AES-GCM accepts 128 and 192 bit keys" {
	nonce := "012345678901".to_bytes()
	size_list List[UInt] := [16, 24]

	for size in size_list {
		key := "0123456789012345678901234567890123".to_bytes().slice(0, size)?
		boxed := seal(key, nonce, "secret".to_bytes(), "".to_bytes())?
		expect_equal(open(key, nonce, boxed, "".to_bytes())?, "secret".to_bytes())?
	}
}

test "incremental hashers match one-shot digests" {
	var hasher = HashAlgorithm.Sha256.hasher()
	hasher.update("a".to_bytes())
	hasher.update("bc".to_bytes())
	expect_equal(hasher.finish(), HashAlgorithm.Sha256.digest("abc".to_bytes()))?
	hasher.update("abc".to_bytes())
	expect_equal(hasher.finish(), HashAlgorithm.Sha256.digest("abc".to_bytes()))?

	var mac = HashAlgorithm.Sha256.hmac_hasher("key".to_bytes())
	mac.update("The quick brown fox jumps over the lazy dog".to_bytes())
	expect_equal(
		hex_encode(mac.finish()),
		"f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"
	)?
}

test "AES CTR and CBC round trip" {
	key := "0123456789012345".to_bytes()
	iv := "abcdefghijklmnop".to_bytes()
	message := "attack at dawn, attack at dawn".to_bytes()
	stream := aes_ctr(key, iv, message)?
	expect_equal(aes_ctr(key, iv, stream)?, message)?

	boxed := aes_cbc_encrypt(key, iv, message)?
	expect_equal(boxed.length(), 32)?
	expect_equal(aes_cbc_decrypt(key, iv, boxed)?, message)?

	bad Bytes! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(aes_cbc_decrypt(key, "short".to_bytes(), boxed), bad)?
}

test "ECDSA signs and ECDH agrees" {
	private := ec_generate(Curve.P256)?
	public := public_key_der(private)?
	signature := ecdsa_sign(private, HashAlgorithm.Sha256, "m".to_bytes())?
	expect_true(ecdsa_verify(public, HashAlgorithm.Sha256, "m".to_bytes(), signature))?
	expect_false(ecdsa_verify(public, HashAlgorithm.Sha256, "x".to_bytes(), signature))?

	for alg in [HashAlgorithm.Md5, HashAlgorithm.Sha512, HashAlgorithm.Sha3_256] {
		empty := ecdsa_sign(private, alg, Bytes())?
		expect_true(ecdsa_verify(public, alg, Bytes(), empty))?
		expect_false(ecdsa_verify(public, alg, "m".to_bytes(), empty))?
	}

	for curve in [Curve.P256, Curve.P384, Curve.X25519] {
		a := ec_generate(curve)?
		b := ec_generate(curve)?
		left := ecdh_shared_secret(a, public_key_der(b)?)?
		right := ecdh_shared_secret(b, public_key_der(a)?)?
		expect_equal(left, right)?
	}
}

test "RSA signs and encrypts" {
	private := rsa_generate(2048)?
	public := public_key_der(private)?
	data := "payload".to_bytes()
	signature := rsa_sign(private, HashAlgorithm.Sha256, data)?
	expect_true(rsa_verify(public, HashAlgorithm.Sha256, data, signature))?
	expect_false(
		rsa_verify(public, HashAlgorithm.Sha256, "other".to_bytes(), signature)
	)?

	pss := rsa_sign_pss(private, HashAlgorithm.Sha256, data)?
	expect_true(rsa_verify_pss(public, HashAlgorithm.Sha256, data, pss))?

	sealed := rsa_encrypt(public, HashAlgorithm.Sha256, data)?
	expect_equal(rsa_decrypt(private, HashAlgorithm.Sha256, sealed)?, data)?
}
// expect-exit: 0
// expect-tests: passed=10 failed=0
