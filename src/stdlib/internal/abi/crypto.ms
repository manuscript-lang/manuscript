// ms: allow_effect ffi

// Every native of the crypto domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	CryptoHasher, ZlibDecoder, ZlibEncoder from "@std/internal/abi/types.ms",
)

export extern fn ms_zlib_crc32(crc UInt32, data Bytes) UInt32

export extern fn ms_zlib_adler32(adler UInt32, data Bytes) UInt32

export extern fn ms_zlib_encoder_new(format, level Int) Ptr[ZlibEncoder]!

export extern fn ms_zlib_encode(
	enc Ptr[ZlibEncoder]?, data Bytes, flush, max_bytes Int
) Bytes!

export extern fn ms_zlib_encoder_free(enc Ptr[ZlibEncoder]?) Void

export extern fn ms_zlib_decoder_new(format, max_bytes Int) Ptr[ZlibDecoder]!

export extern fn ms_zlib_decode(dec Ptr[ZlibDecoder]?, data Bytes, eof Bool) Bytes!

export extern fn ms_zlib_decoder_free(dec Ptr[ZlibDecoder]?) Void

export extern fn ms_aes_seal(key, nonce, data, aad Bytes) Bytes!

export extern fn ms_aes_open(key, nonce, data, aad Bytes) Bytes!

export extern fn ms_aes_stream(mode Int, decrypt Bool, key, iv, data Bytes) Bytes!

export extern fn ms_chacha20(key, nonce Bytes, counter Int, data Bytes) Bytes!

export extern fn ms_poly1305(key, data Bytes) Bytes!

export extern fn ms_chacha20poly1305_seal(key, nonce, data, aad Bytes) Bytes!

export extern fn ms_chacha20poly1305_open(key, nonce, data, aad Bytes) Bytes!

export extern fn ms_rsa_generate(bits Int) Bytes!

export extern fn ms_ec_generate(curve Int) Bytes!

export extern fn ms_pk_public_der(private_key Bytes) Bytes!

export extern fn ms_pk_sign(scheme Int, private_key Bytes, alg Int, data Bytes) Bytes!

export extern fn ms_pk_verify(
	scheme Int, public_key Bytes, alg Int, data, sig Bytes
) Bool

export extern fn ms_ed25519_sign(seed, data Bytes) Bytes!

export extern fn ms_ed25519_public(seed Bytes) Bytes!

export extern fn ms_ed25519_verify(key, data, sig Bytes) Bool

export extern fn ms_ecdh(private_key, peer_public_key Bytes) Bytes!

export extern fn ms_rsa_encrypt(public_key Bytes, alg Int, message Bytes) Bytes!

export extern fn ms_rsa_decrypt(private_key Bytes, alg Int, ciphertext Bytes) Bytes!

export extern fn ms_crypto_digest(alg Int, data Bytes) Bytes!

export extern fn ms_crypto_hmac(alg Int, key, data Bytes) Bytes!

export extern fn ms_crypto_pbkdf2(
	alg Int, password, salt Bytes, iterations, length Int
) Bytes!

export extern fn ms_crypto_hkdf(alg Int, secret, salt, info Bytes, length Int) Bytes!

export extern fn ms_crypto_equal(left, right Bytes) Bool

export extern fn ms_crypto_hasher_new(alg Int, key Bytes, hmac Bool) Ptr[CryptoHasher]?

export extern fn ms_crypto_hasher_update(hasher Ptr[CryptoHasher]?, data Bytes) Void

export extern fn ms_crypto_hasher_finish(hasher Ptr[CryptoHasher]?) Bytes

export extern fn ms_crypto_hasher_free(hasher Ptr[CryptoHasher]?) Void

// The stamp `millis * 4096 + sequence` of the next version-7 UUID made at `millis`,
// strictly greater than every earlier one. A new millisecond starts the sequence at
// `seed` modulo 2048.
export extern fn msstd_random_v7_next(millis, seed Int) Int

export extern fn ms_random_bytes(count Int) Bytes!

export extern fn ms_random_u64() Int!

// The operating system's entropy: exactly `count` bytes, `count` from 0 through 16 MiB.
export fn entropy_bytes(count UInt) Bytes! {
	return ms_random_bytes(count.to_int() or -1)
}
