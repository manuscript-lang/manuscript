// ms: allow_effect std.clock.read
// ms: allow_effect ffi

/*
Cryptographic hashes, message authentication, key derivation, encryption and signatures over `Bytes`.
It covers SHA-2 and SHA-3 digests (plus legacy MD5 and SHA-1), HMAC, PBKDF2 and HKDF (`HashAlgorithm`), AES-GCM (`seal` and `open`), AES-CTR and AES-CBC,
Ed25519 (`sign` and `verify`), ECDSA and ECDH on P-256, P-384, P-521 and X25519 (`Curve`), RSA, and constant-time comparison helpers.
Failures such as a wrong key length (EINVAL) or a failed authentication (EAUTH) return an `Error`; the `verify` functions return `false` instead.
For non-cryptographic hashes and CRCs see `@std/data/checksum.ms`, and for BLAKE2 and ChaCha20-Poly1305 see
`@std/crypto/blake2.ms` and `@std/crypto/chacha20poly1305.ms`.
*/
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	panic from "@std/core.ms",
	ReadStream from "@std/io/io.ms",

	ms_aes_open, ms_aes_seal, ms_aes_stream, ms_crypto_digest, ms_crypto_equal,
	ms_crypto_hasher_finish, ms_crypto_hasher_free, ms_crypto_hasher_new,
	ms_crypto_hasher_update, ms_crypto_hkdf, ms_crypto_hmac, ms_crypto_pbkdf2,
	ms_ec_generate, ms_ecdh, ms_ed25519_public, ms_ed25519_sign, ms_ed25519_verify,
	ms_pk_public_der, ms_pk_sign, ms_pk_verify, ms_rsa_decrypt, ms_rsa_encrypt,
	ms_rsa_generate from "@std/internal/abi/crypto.ms",
	AES_CBC, AES_CTR, CURVE_P256, CURVE_P384, CURVE_P521, CURVE_X25519,
	CryptoHasher as NativeHasher, HASH_MD5, HASH_SHA1, HASH_SHA224, HASH_SHA256,
	HASH_SHA384, HASH_SHA3_256, HASH_SHA3_384, HASH_SHA3_512, HASH_SHA512, PK_ECDSA,
	PK_RSA_PKCS1, PK_RSA_PSS from "@std/internal/abi/types.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

fn alg_index(alg HashAlgorithm) Int {
	return match alg {
		Md5 => HASH_MD5
		Sha1 => HASH_SHA1
		Sha224 => HASH_SHA224
		Sha256 => HASH_SHA256
		Sha384 => HASH_SHA384
		Sha512 => HASH_SHA512
		Sha3_256 => HASH_SHA3_256
		Sha3_384 => HASH_SHA3_384
		Sha3_512 => HASH_SHA3_512
	}
}

fn curve_index(curve Curve) Int {
	return match curve {
		P256 => CURVE_P256
		P384 => CURVE_P384
		P521 => CURVE_P521
		X25519 => CURVE_X25519
	}
}

fn crypto_digest(alg HashAlgorithm, data &Bytes) Bytes {
	return ms_crypto_digest(alg_index(alg), data).get_or(Bytes([]))
}

// A streaming digest or HMAC; `finish` returns the digest so far and starts over.
type DigestHasher {
	native Ptr[NativeHasher]?
}

fn move DigestHasher.drop() Void {
	ms_crypto_hasher_free(self.native)
}

fn move DigestHasher.close() Void! {
	return ok()
}

fn var DigestHasher.update(data &Bytes) Void {
	ms_crypto_hasher_update(self.native, data)
}

fn var DigestHasher.finish() Bytes {
	return ms_crypto_hasher_finish(self.native)
}

// Reports whether two byte strings are equal, without making the comparison time depend
// on their contents. Different lengths are unequal, and the length itself is not
// hidden. Use it to compare secrets such as MACs and tokens instead of `==`.
export fn constant_time_equal(left, right &Bytes) Bool {
	return ms_crypto_equal(left, right)
}

// Returns `left` if `choice` is 1 and `right` if it is 0, without branching on
// `choice`. Any other `choice` faults.
export fn constant_time_select(choice, left, right Int) Int {
	if choice != 0 and choice != 1 {
		panic("crypto: choice must be 0 or 1")
	}

	mask := -choice
	return (mask & left) | ((~mask) & right)
}

// Returns 1 if `left <= right` and 0 otherwise, without branching on the values.
// Both must be in 0 through 2^62 or the result is unspecified.
export fn constant_time_less_or_equal(left, right Int) Int {
	return 1 + ((right - left) >> 63)
}

// Returns the byte-wise exclusive OR of two equal-length byte strings. Strings of
// different lengths return EINVAL.
export fn xor_bytes(left, right &Bytes) Bytes! {
	if left.length() != right.length() {
		return error(Error("crypto: invalid input", kind: "EINVAL"))
	}

	var out = BytesBuilder()
	out.reserve(left.length())
	for index in 0..left.length() {
		out.append(
			(
				left.get(index).to_int() ^ right.get(index).to_int()
			).to_uint8_wrapping()
		)
	}
	return ok(out.build())
}

// Authenticates and decrypts a value produced by `seal` using AES-GCM with a 16, 24 or
// 32-byte key and the same 12-byte nonce and associated data. A key or nonce of the
// wrong length returns EINVAL. Wrong associated data, an altered or too short
// ciphertext, or the wrong key returns EAUTH.
export fn open(key, nonce, ciphertext, associated_data &Bytes) Bytes! {
	return ms_aes_open(key, nonce, ciphertext, associated_data)
}

// Derives the Ed25519 public key (32 bytes) for a 32-byte private seed. A seed of any
// other length returns EINVAL.
export fn public_key(seed &Bytes) Bytes! {
	return ms_ed25519_public(seed)
}

// Encrypts and authenticates plaintext with AES-GCM using a 16, 24 or 32-byte key and
// 12-byte nonce, and returns the ciphertext followed by a 16-byte tag. A key or nonce
// of the wrong length returns EINVAL. The caller supplies a nonce that is unique for
// each message under the key.
export fn seal(key, nonce, plaintext, associated_data &Bytes) Bytes! {
	return ms_aes_seal(key, nonce, plaintext, associated_data)
}

// Signs data with a 32-byte Ed25519 private seed and returns the 64-byte signature. A
// seed of any other length returns EINVAL.
export fn sign(seed, data &Bytes) Bytes! {
	return ms_ed25519_sign(seed, data)
}

// Reports whether `signature` is a valid Ed25519 signature of `data` under the 32-byte
// public key. A malformed key or signature gives `false`.
export fn verify(key, data, signature &Bytes) Bool {
	return ms_ed25519_verify(key, data, signature)
}

// Selects an elliptic curve for ECDSA and ECDH keys.
export enum Curve {
	P256  // NIST P-256 (secp256r1).
	P384  // NIST P-384 (secp384r1).
	P521  // NIST P-521 (secp521r1).
	X25519  // Curve25519, valid for key agreement (`ecdh_shared_secret`) only.
}

// Hashes or authenticates data supplied in chunks. Create one with
// `HashAlgorithm.hasher` or `HashAlgorithm.hmac_hasher`.
export interface Hasher {
	// Appends data to the running hash.
	var fn update(data &Bytes) Void
	// Returns the digest of all data supplied since creation or the last `finish`, then
	// resets the state.
	var fn finish() Bytes
}

/*
Reads `input` to the end and returns its digest under `algorithm`, as `HashAlgorithm.digest` does for bytes in
hand. It keeps no input bytes, and it consumes and closes the stream. A failed read returns its error.
*/
export fn digest(input ReadStream[Bytes], algorithm HashAlgorithm) Bytes! {
	var hasher = algorithm.hasher()
	var source = input
	for chunk in source {
		hasher.update(chunk)
	}
	source.close()?
	return ok(hasher.finish())
}

// Encrypts or decrypts data with AES in CTR mode; the same call does both. `key` is 16,
// 24 or 32 bytes and `iv` is the 16-byte initial counter block. A wrong key or `iv`
// length returns EINVAL. CTR does not authenticate; use `seal` when tampering matters.
export fn aes_ctr(key, iv, data &Bytes) Bytes! {
	return ms_aes_stream(AES_CTR, false, key, iv, data)
}

// Encrypts with AES in CBC mode and PKCS#7 padding. `key` is 16, 24 or 32 bytes; `iv`
// is 16 bytes. A wrong key or `iv` length returns EINVAL. CBC does not authenticate;
// use `seal` when tampering matters.
export fn aes_cbc_encrypt(key, iv, plaintext &Bytes) Bytes! {
	return ms_aes_stream(AES_CBC, false, key, iv, plaintext)
}

// Decrypts AES-CBC data and removes PKCS#7 padding. Returns EINVAL for a bad key or IV
// length or a ciphertext length that is not a positive multiple of 16, and EAUTH for
// invalid padding.
export fn aes_cbc_decrypt(key, iv, ciphertext &Bytes) Bytes! {
	return ms_aes_stream(AES_CBC, true, key, iv, ciphertext)
}

// Generates an elliptic-curve private key on `curve` (usable for ECDSA and ECDH) and
// returns it as PKCS#8 DER bytes.
export fn ec_generate(curve Curve) Bytes! {
	return ms_ec_generate(curve_index(curve))
}

// Returns the PKIX (SubjectPublicKeyInfo) DER public key for a PKCS#8 DER private key.
// Works for ECDSA, X25519, Ed25519 and RSA private keys; other input returns EINVAL.
export fn public_key_der(private_key &Bytes) Bytes! {
	return ms_pk_public_der(private_key)
}

// Signs the digest of data with an ECDSA private key (PKCS#8 DER) and returns an ASN.1
// DER signature. A key that is not an ECDSA key, such as an X25519 or RSA key, returns
// EINVAL.
export fn ecdsa_sign(private_key &Bytes, hash HashAlgorithm, data &Bytes) Bytes! {
	return ms_pk_sign(PK_ECDSA, private_key, alg_index(hash), data)
}

// Reports whether an ASN.1 DER ECDSA signature is valid for `data` under a PKIX DER
// public key and the same `hash` that signed it. Malformed keys or signatures return
// `false`.
export fn ecdsa_verify(
	public_key &Bytes, hash HashAlgorithm, data, signature &Bytes
) Bool {
	return ms_pk_verify(PK_ECDSA, public_key, alg_index(hash), data, signature)
}

// Computes the shared secret between a PKCS#8 DER private key and a PKIX DER public
// key. Both keys must use the same curve (P-256, P-384, P-521 or X25519), or the call
// returns EINVAL.
export fn ecdh_shared_secret(private_key, peer_public_key &Bytes) Bytes! {
	return ms_ecdh(private_key, peer_public_key)
}

// Generates an RSA private key of `bits` (2048 through 8192) as PKCS#8 DER bytes. Other
// sizes return EINVAL.
export fn rsa_generate(bits Int) Bytes! {
	return ms_rsa_generate(bits)
}

// Signs the digest of data with RSASSA-PKCS1-v1_5 using a PKCS#8 DER RSA private key.
// A key that is not an RSA key returns EINVAL.
export fn rsa_sign(private_key &Bytes, hash HashAlgorithm, data &Bytes) Bytes! {
	return ms_pk_sign(PK_RSA_PKCS1, private_key, alg_index(hash), data)
}

// Reports whether an RSASSA-PKCS1-v1_5 signature is valid for `data` under a PKIX DER
// RSA public key and the same `hash` that signed it.
export fn rsa_verify(
	public_key &Bytes, hash HashAlgorithm, data, signature &Bytes
) Bool {
	return ms_pk_verify(PK_RSA_PKCS1, public_key, alg_index(hash), data, signature)
}

// Signs the digest of data with RSASSA-PSS (salt length equal to the digest size).
export fn rsa_sign_pss(private_key &Bytes, hash HashAlgorithm, data &Bytes) Bytes! {
	return ms_pk_sign(PK_RSA_PSS, private_key, alg_index(hash), data)
}

// Reports whether an RSASSA-PSS signature produced with a digest-sized salt is valid
// for `data` under a PKIX DER RSA public key.
export fn rsa_verify_pss(
	public_key &Bytes, hash HashAlgorithm, data, signature &Bytes
) Bool {
	return ms_pk_verify(PK_RSA_PSS, public_key, alg_index(hash), data, signature)
}

// Encrypts a short message with RSA-OAEP using the given hash and a PKIX DER public
// key. A message too long for the key size, or a key that is not an RSA key, returns
// EINVAL.
export fn rsa_encrypt(public_key &Bytes, hash HashAlgorithm, message &Bytes) Bytes! {
	return ms_rsa_encrypt(public_key, alg_index(hash), message)
}

// Decrypts an RSA-OAEP message with a PKCS#8 DER private key and the `hash` used to
// encrypt. Returns EAUTH when decryption is rejected, including a wrong `hash` or a
// ciphertext of the wrong length, and EINVAL for a key that is not an RSA key.
export fn rsa_decrypt(
	private_key &Bytes, hash HashAlgorithm, ciphertext &Bytes
) Bytes! {
	return ms_rsa_decrypt(private_key, alg_index(hash), ciphertext)
}

// Selects a supported hash algorithm for digests, HMAC, PBKDF2 and HKDF. Md5 and Sha1
// exist for interoperability with existing formats; prefer SHA-2 or SHA-3 for new
// designs.
export enum HashAlgorithm {
	Md5  // MD5, producing a 16-byte digest or HMAC. Not collision resistant.
	Sha1  // SHA-1, producing a 20-byte digest or HMAC. Not collision resistant.
	Sha224  // SHA-224, producing a 28-byte digest or HMAC.
	Sha256  // SHA-256, producing a 32-byte digest or HMAC.
	Sha384  // SHA-384, producing a 48-byte digest or HMAC.
	Sha512  // SHA-512, producing a 64-byte digest or HMAC.
	Sha3_256  // SHA3-256, producing a 32-byte digest or HMAC.
	Sha3_384  // SHA3-384, producing a 48-byte digest or HMAC.
	Sha3_512  // SHA3-512, producing a 64-byte digest or HMAC.
}

// Returns the digest of `data` as `Bytes` of this algorithm's fixed length. It never
// fails and leaves `data` unchanged.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import HashAlgorithm from "@std/crypto/crypto.ms"
// import hex_encode from "@std/data/encoding.ms"
//
// digest := HashAlgorithm.Sha256.digest("abc".to_bytes())
// print(hex_encode(digest))
// ```
fn HashAlgorithm.digest(data &Bytes) Bytes {
	return crypto_digest(self, data)
}

// Computes HMAC of `data` under `key` with this algorithm. Any key length, including an
// empty key, is accepted.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import HashAlgorithm from "@std/crypto/crypto.ms"
//
// mac := HashAlgorithm.Sha256.hmac("key".to_bytes(), "message".to_bytes())?
// print(mac.length())
// ```
fn HashAlgorithm.hmac(key, data &Bytes) Bytes! {
	return ms_crypto_hmac(alg_index(self), key, data)
}

// Derives a key of `length` bytes with PBKDF2-HMAC using this algorithm and the given
// iteration count. Returns EINVAL for zero iterations or a length outside
// 1 through 1048576.
fn HashAlgorithm.derive_key(password, salt &Bytes, iterations, length UInt) Bytes! {
	rounds := iterations.to_int()
	size := length.to_int()
	if rounds == null or size == null { return error(invalid_input()) }

	return ms_crypto_pbkdf2(alg_index(self), password, salt, rounds, size)
}

/*
Derives `length` bytes from `secret` with HKDF (RFC 5869) using this algorithm.
An empty `salt` uses the algorithm's zero-filled default. Returns EINVAL when
`length` is zero or exceeds 255 times the digest size.
*/
fn HashAlgorithm.hkdf(secret, salt, info &Bytes, length UInt) Bytes! {
	size := length.to_int()
	if size == null { return error(invalid_input()) }

	return ms_crypto_hkdf(alg_index(self), secret, salt, info, size)
}

// Creates an incremental hasher for this algorithm.
fn HashAlgorithm.hasher() Hasher {
	return DigestHasher(native: ms_crypto_hasher_new(alg_index(self), Bytes([]), false))
}

// Creates an incremental HMAC with this algorithm and `key`; its `finish` returns the
// same bytes as `hmac` over all the data.
fn HashAlgorithm.hmac_hasher(key &Bytes) Hasher {
	return DigestHasher(native: ms_crypto_hasher_new(alg_index(self), key, true))
}
