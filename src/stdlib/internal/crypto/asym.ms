// ms: allow_effect ffi

// Public-key operations: RSA, ECDSA, ECDH, X25519 and Ed25519. Keys are the DER bytes
// the program holds; runtime/std/crypto_pk.c parses them and does the work.

import (
	Bytes from "@std/bytes.ms",
	Curve, HashAlgorithm from "@std/crypto/crypto.ms",

	PK_ECDSA, PK_RSA_PKCS1, PK_RSA_PSS from "@std/internal/abi.ms",
	alg_index, curve_index from "@std/internal/crypto/crypto.ms",
)

extern fn ms_rsa_generate(bits Int) Bytes!

extern fn ms_ec_generate(curve Int) Bytes!

extern fn ms_pk_public_der(private_key Bytes) Bytes!

extern fn ms_pk_sign(scheme Int, private_key Bytes, alg Int, data Bytes) Bytes!

extern fn ms_pk_verify(scheme Int, public_key Bytes, alg Int, data, sig Bytes) Bool

extern fn ms_ed25519_sign(seed, data Bytes) Bytes!

extern fn ms_ed25519_public(seed Bytes) Bytes!

extern fn ms_ed25519_verify(key, data, sig Bytes) Bool

extern fn ms_ecdh(private_key, peer_public_key Bytes) Bytes!

extern fn ms_rsa_encrypt(public_key Bytes, alg Int, message Bytes) Bytes!

extern fn ms_rsa_decrypt(private_key Bytes, alg Int, ciphertext Bytes) Bytes!

export fn crypto_ecdsa_generate(curve Curve) Bytes! {
	return ms_ec_generate(curve_index(curve))
}

export fn crypto_public_key_der(private_key &Bytes) Bytes! {
	return ms_pk_public_der(private_key)
}

export fn crypto_ecdsa_sign(private_key &Bytes, alg HashAlgorithm, data &Bytes) Bytes! {
	return ms_pk_sign(PK_ECDSA, private_key, alg_index(alg), data)
}

export fn crypto_ecdsa_verify(
	public_key &Bytes, alg HashAlgorithm, data, signature &Bytes
) Bool {
	return ms_pk_verify(PK_ECDSA, public_key, alg_index(alg), data, signature)
}

export fn crypto_ecdh_shared_secret(private_key, peer_public_key &Bytes) Bytes! {
	return ms_ecdh(private_key, peer_public_key)
}

export fn crypto_rsa_generate(bits Int) Bytes! {
	return ms_rsa_generate(bits)
}

export fn crypto_rsa_sign(private_key &Bytes, alg HashAlgorithm, data &Bytes) Bytes! {
	return ms_pk_sign(PK_RSA_PKCS1, private_key, alg_index(alg), data)
}

export fn crypto_rsa_sign_pss(
	private_key &Bytes, alg HashAlgorithm, data &Bytes
) Bytes! {
	return ms_pk_sign(PK_RSA_PSS, private_key, alg_index(alg), data)
}

export fn crypto_rsa_verify(
	public_key &Bytes, alg HashAlgorithm, data, signature &Bytes
) Bool {
	return ms_pk_verify(PK_RSA_PKCS1, public_key, alg_index(alg), data, signature)
}

export fn crypto_rsa_verify_pss(
	public_key &Bytes, alg HashAlgorithm, data, signature &Bytes
) Bool {
	return ms_pk_verify(PK_RSA_PSS, public_key, alg_index(alg), data, signature)
}

export fn crypto_rsa_encrypt(
	public_key &Bytes, alg HashAlgorithm, message &Bytes
) Bytes! {
	return ms_rsa_encrypt(public_key, alg_index(alg), message)
}

export fn crypto_rsa_decrypt(
	private_key &Bytes, alg HashAlgorithm, ciphertext &Bytes
) Bytes! {
	return ms_rsa_decrypt(private_key, alg_index(alg), ciphertext)
}

export fn crypto_sign(seed, data &Bytes) Bytes! {
	return ms_ed25519_sign(seed, data)
}

export fn crypto_public_key(seed &Bytes) Bytes! {
	return ms_ed25519_public(seed)
}

export fn crypto_verify(key, data, signature &Bytes) Bool {
	return ms_ed25519_verify(key, data, signature)
}
