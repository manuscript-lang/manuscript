// ms: allow_effect ffi

// Every native of the crypto domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	CInt, ConstPtr, Ptr from "@std/c.ms",
	Decimal from "@std/math/decimal.ms",

	Bignum, BnCtx, CryptoHasher as NativeHasher, ZlibDecoder as NativeDecoder,
	ZlibEncoder as NativeEncoder from "@std/internal/abi/types.ms",
)

export extern fn ms_zlib_crc32(crc UInt32, data Bytes) UInt32

export extern fn ms_zlib_adler32(adler UInt32, data Bytes) UInt32

export extern fn ms_zlib_encoder_new(format, level Int) Ptr[NativeEncoder]!

export extern fn ms_zlib_encode(
	enc Ptr[NativeEncoder]?, data Bytes, flush, max_bytes Int
) Bytes!

export extern fn ms_zlib_encoder_free(enc Ptr[NativeEncoder]?) Void

export extern fn ms_zlib_decoder_new(format, max_bytes Int) Ptr[NativeDecoder]!

export extern fn ms_zlib_decode(dec Ptr[NativeDecoder]?, data Bytes, eof Bool) Bytes!

export extern fn ms_zlib_decoder_free(dec Ptr[NativeDecoder]?) Void

export extern fn BN_new() Ptr[Bignum]?

export extern fn BN_free(a Ptr[Bignum]?) Void

export extern fn BN_dup(a ConstPtr[Bignum]?) Ptr[Bignum]?

export extern fn BN_add(r Ptr[Bignum], a, b ConstPtr[Bignum]) CInt

export extern fn BN_sub(r Ptr[Bignum], a, b ConstPtr[Bignum]) CInt

export extern fn BN_mul(r Ptr[Bignum], a, b ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

export extern fn BN_div(
	dv, rem Ptr[Bignum]?, m, d ConstPtr[Bignum], ctx Ptr[BnCtx]
) CInt

export extern fn BN_nnmod(r Ptr[Bignum], m, d ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

export extern fn BN_cmp(a, b ConstPtr[Bignum]) CInt

export extern fn BN_mod_exp(
	r Ptr[Bignum], a, p, m ConstPtr[Bignum], ctx Ptr[BnCtx]
) CInt

export extern fn BN_mod_inverse(
	ret Ptr[Bignum]?, a, n ConstPtr[Bignum], ctx Ptr[BnCtx]
) Ptr[Bignum]?

export extern fn BN_lshift(r Ptr[Bignum], a ConstPtr[Bignum], n CInt) CInt

export extern fn BN_rshift(r Ptr[Bignum], a ConstPtr[Bignum], n CInt) CInt

export extern fn BN_is_negative(b ConstPtr[Bignum]) CInt

export extern fn BN_is_zero(a ConstPtr[Bignum]) CInt

export extern fn BN_is_one(a ConstPtr[Bignum]) CInt

export extern fn BN_num_bits(a ConstPtr[Bignum]) CInt

export extern fn BN_clear_bit(a Ptr[Bignum], n CInt) CInt

export extern fn msstd_decimal_from_int(value Int) Decimal

export extern fn msstd_decimal_parts(
	value Decimal, var lo &UInt64, var hi, exp &Int
) Void

export extern fn msstd_decimal_make(lo UInt64, hi, exp Int) Decimal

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

export extern fn ms_crypto_hasher_new(alg Int, key Bytes, hmac Bool) Ptr[NativeHasher]?

export extern fn ms_crypto_hasher_update(hasher Ptr[NativeHasher]?, data Bytes) Void

export extern fn ms_crypto_hasher_finish(hasher Ptr[NativeHasher]?) Bytes

export extern fn ms_crypto_hasher_free(hasher Ptr[NativeHasher]?) Void

// The stamp `millis * 4096 + sequence` of the next version-7 UUID made at `millis`,
// strictly greater than every earlier one. A new millisecond starts the sequence at
// `seed` modulo 2048.
export extern fn msstd_random_v7_next(millis, seed Int) Int

export extern fn ms_random_bytes(count Int) Bytes!

export extern fn ms_random_u64() Int!

// Parses `text` into `value`; a nonzero status means the text is not exactly a Decimal.
export extern fn msstd_decimal_parse(text String, var value &Decimal) UInt8
