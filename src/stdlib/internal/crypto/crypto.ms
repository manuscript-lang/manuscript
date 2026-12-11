// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Curve, HashAlgorithm from "@std/crypto/crypto.ms",

	CURVE_P256,
	CURVE_P384,
	CURVE_P521,
	CURVE_X25519,
	CryptoHasher as NativeHasher,
	HASH_MD5,
	HASH_SHA1,
	HASH_SHA224,
	HASH_SHA256,
	HASH_SHA384,
	HASH_SHA3_256,
	HASH_SHA3_384,
	HASH_SHA3_512,
	HASH_SHA512 from "@std/internal/abi.ms",
)

extern fn ms_crypto_digest(alg Int, data Bytes) Bytes!

extern fn ms_crypto_hmac(alg Int, key, data Bytes) Bytes!

extern fn ms_crypto_pbkdf2(alg Int, password, salt Bytes, iterations, length Int) Bytes!

extern fn ms_crypto_hkdf(alg Int, secret, salt, info Bytes, length Int) Bytes!

extern fn ms_crypto_equal(left, right Bytes) Bool

extern fn ms_crypto_hasher_new(alg Int, key Bytes, hmac Bool) NativeHasher

extern fn ms_crypto_hasher_update(hasher NativeHasher, data Bytes) Void

extern fn ms_crypto_hasher_finish(hasher NativeHasher) Bytes

export fn alg_index(alg HashAlgorithm) Int {
	match alg {
		Md5 => return HASH_MD5
		Sha1 => return HASH_SHA1
		Sha224 => return HASH_SHA224
		Sha256 => return HASH_SHA256
		Sha384 => return HASH_SHA384
		Sha512 => return HASH_SHA512
		Sha3_256 => return HASH_SHA3_256
		Sha3_384 => return HASH_SHA3_384
		Sha3_512 => return HASH_SHA3_512
	}
}

export fn curve_index(curve Curve) Int {
	match curve {
		P256 => return CURVE_P256
		P384 => return CURVE_P384
		P521 => return CURVE_P521
		X25519 => return CURVE_X25519
	}
}

// The bytes of a count as the native's Int; a count past Int's range reads as -1, which
// the native rejects.
fn int_of(n UInt) Int {
	return n.to_int() or -1
}

export fn crypto_digest(alg HashAlgorithm, data &Bytes) Bytes {
	return ms_crypto_digest(alg_index(alg), data).get_or(Bytes([]))
}

export fn sha1_digest(data &Bytes) Bytes {
	return crypto_digest(HashAlgorithm.Sha1, data)
}

export fn crypto_hmac(alg HashAlgorithm, key, data &Bytes) Bytes! {
	return ms_crypto_hmac(alg_index(alg), key, data)
}

export fn crypto_derive_key(
	alg HashAlgorithm, password, salt &Bytes, iterations, length UInt
) Bytes! {
	return ms_crypto_pbkdf2(
		alg_index(alg), password, salt, int_of(iterations), int_of(length)
	)
}

export fn crypto_hkdf(
	alg HashAlgorithm, secret, salt, info &Bytes, length UInt
) Bytes! {
	return ms_crypto_hkdf(alg_index(alg), secret, salt, info, int_of(length))
}

export fn crypto_constant_time_equal(left, right &Bytes) Bool {
	return ms_crypto_equal(left, right)
}

// A streaming digest or HMAC; `finish` returns the digest so far and starts over.
export type CryptoHasher {
	raw NativeHasher
}

fn move CryptoHasher.close() Void! {
	return ok()
}

fn var CryptoHasher.update(data &Bytes) Void {
	ms_crypto_hasher_update(self.raw, data)
}

fn var CryptoHasher.finish() Bytes {
	return ms_crypto_hasher_finish(self.raw)
}

export fn crypto_hasher_new(alg HashAlgorithm) CryptoHasher {
	return CryptoHasher(raw: ms_crypto_hasher_new(alg_index(alg), Bytes([]), false))
}

export fn crypto_hmac_hasher_new(alg HashAlgorithm, key &Bytes) CryptoHasher {
	return CryptoHasher(raw: ms_crypto_hasher_new(alg_index(alg), key, true))
}
