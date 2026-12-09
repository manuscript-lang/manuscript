// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	Curve, HashAlgorithm from "@std/crypto/crypto.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	alg_index,
	crypto_bytes_from,
	crypto_digest,
	crypto_invalid_input,
	crypto_unsupported,
	curve_index,
	free_opt,
	md_of,
	to_cint,
	to_csize from "@std/internal/crypto.ms",
	append_pkcs8_25519_prefix,
	append_spki_25519_prefix from "@std/internal/crypto_asn1.ms",
	EvpPkey,
	K_ED25519,
	K_P256,
	K_P384,
	K_P521,
	K_RSA,
	K_X25519,
	export_generated,
	parse_private,
	parse_public from "@std/internal/crypto_key.ms",
)

extern type EvpPkeyCtx

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn OPENSSL_cleanse(ptr Ptr[Void], len CSize) Void

extern fn CRYPTO_free(ptr Ptr[Void]?, file ConstPtr[Void]?, line CInt) Void

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn EVP_PKEY_get_raw_public_key(
	pkey Ptr[EvpPkey],
	pub Ptr[Void],
	len Ptr[CSize],
) CInt

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn EVP_PKEY_CTX_new(pkey Ptr[EvpPkey], impl Ptr[Void]?) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_new_from_name(
	libctx Ptr[Void]?,
	name ConstPtr[Void],
	propq ConstPtr[Void]?,
) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_free(ctx Ptr[EvpPkeyCtx]?) Void

extern fn EVP_PKEY_keygen_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_generate(ctx Ptr[EvpPkeyCtx], ppkey Ptr[Ptr[EvpPkey]?]) CInt

extern fn EVP_PKEY_sign_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_sign(
	ctx Ptr[EvpPkeyCtx],
	sig Ptr[Void],
	siglen Ptr[CSize],
	tbs ConstPtr[Void],
	tbslen CSize,
) CInt

extern fn EVP_PKEY_verify_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_verify(
	ctx Ptr[EvpPkeyCtx],
	sig ConstPtr[Void],
	siglen CSize,
	tbs ConstPtr[Void],
	tbslen CSize,
) CInt

extern fn EVP_PKEY_derive_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_derive_set_peer(ctx Ptr[EvpPkeyCtx], peer Ptr[EvpPkey]) CInt

extern fn EVP_PKEY_derive(ctx Ptr[EvpPkeyCtx], key Ptr[Void], keylen Ptr[CSize]) CInt

extern fn EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx Ptr[EvpPkeyCtx], nid CInt) CInt

extern fn i2d_PUBKEY(a Ptr[EvpPkey], pp Ptr[Ptr[UInt8]?]) CInt

NID_UNDEF := 0
NID_P256 := 415
NID_P384 := 715
NID_P521 := 716
ECDH_SECRET_MAX := 66
EC_SIG_MAX := 160

export fn crypto_ecdsa_generate(curve Curve) Bytes! {
	cidx := curve_index(curve)
	if cidx == 3 { return generate_x25519() }

	nid := ec_curve_nid(cidx)
	if nid == NID_UNDEF { return error(crypto_invalid_input()) }

	ctx := EVP_PKEY_CTX_new_from_name(null, bytes_ptr("EC\u{0000}".view_bytes()), null)
	if ctx == null { return error(crypto_invalid_input()) }

	var key Ptr[EvpPkey]? = null
	gen_ok := (
		EVP_PKEY_keygen_init(ctx) == 1
		and EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, to_cint(nid)) > 0
		and EVP_PKEY_generate(ctx, pointer_to(key)) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	return export_generated(key, gen_ok)
}

export fn crypto_public_key_der(private_key Bytes) Bytes! {
	parsed := parse_private(private_key)
	key := parsed.key
	if key == null { return error(crypto_invalid_input()) }
	if parsed.kind == K_X25519 or parsed.kind == K_ED25519 {
		return public_der_25519(key, parsed.kind)
	}

	var der Ptr[UInt8]? = null
	n := i2d_PUBKEY(key, pointer_to(der)).to_int()
	EVP_PKEY_free(key)

	der_nn := der

	if n <= 0 or der_nn == null {
		if der_nn != null { CRYPTO_free(der_nn, null, 0) }
		return error(crypto_invalid_input())
	}

	out := msrt_bytes_from_ptr(der_nn.as_const(), n)
	CRYPTO_free(der_nn, null, 0)
	return ok(out)
}

export fn crypto_ecdsa_sign(private_key Bytes, alg HashAlgorithm, data Bytes) Bytes! {
	if md_of(alg_index(alg)) == null { return error(crypto_unsupported()) }

	parsed := parse_private(private_key)
	key := parsed.key

	if key == null or not is_ec_kind(parsed.kind) {
		EVP_PKEY_free(key)
		return error(crypto_invalid_input())
	}

	out := ec_sign_digest(key, crypto_digest(alg, data))
	EVP_PKEY_free(key)
	return out
}

export fn crypto_ecdsa_verify(
	public_key Bytes,
	alg HashAlgorithm,
	data,
	signature Bytes,
) Bool {
	if md_of(alg_index(alg)) == null { return false }

	parsed := parse_public(public_key)
	key := parsed.key

	if key == null or not is_ec_kind(parsed.kind) {
		EVP_PKEY_free(key)
		return false
	}

	is_ok := ec_verify_digest(key, crypto_digest(alg, data), signature)
	EVP_PKEY_free(key)
	return is_ok
}

export fn crypto_ecdh_shared_secret(private_key, peer_public_key Bytes) Bytes! {
	mine := parse_private(private_key)
	theirs := parse_public(peer_public_key)
	a := mine.key
	b := theirs.key

	if a == null or b == null or not ecdh_compatible(mine.kind, theirs.kind) {
		EVP_PKEY_free(a)
		EVP_PKEY_free(b)
		return error(crypto_invalid_input())
	}

	secret := ecdh_derive(a, b)?
	if mine.kind == K_X25519 and is_all_zero(secret) {
		return error(crypto_invalid_input())
	}

	return ok(secret)
}

fn is_ec_kind(kind Int) Bool {
	return kind == K_P256 or kind == K_P384 or kind == K_P521
}

// X25519 agrees only with X25519 and each NIST curve only with itself; RSA and Ed25519
// keys do not agree.
fn ecdh_compatible(mine, theirs Int) Bool {
	return mine == theirs and mine != K_RSA and mine != K_ED25519
}

fn ec_curve_nid(cidx Int) Int {
	match cidx {
		0 => return NID_P256
		1 => return NID_P384
		2 => return NID_P521
		_ => return NID_UNDEF
	}
}

fn is_all_zero(data Bytes) Bool {
	for i in 0..data.length() {
		if data.get(i).to_int() != 0 { return false }
	}
	return true
}

// A PKCS#8 X25519 private key of 32 random bytes.
fn generate_x25519() Bytes! {
	k_raw := malloc(32)
	if k_raw == null { return error(crypto_invalid_input()) }

	if RAND_bytes(k_raw, 32) != 1 {
		free(k_raw)
		return error(crypto_invalid_input())
	}

	k_bytes := crypto_bytes_from(k_raw, 32)
	OPENSSL_cleanse(k_raw, 32)
	free(k_raw)

	var out = BytesBuilder()
	append_pkcs8_25519_prefix(out, 0x6e)
	out.append_bytes(k_bytes)
	return ok(out.build())
}

// The SubjectPublicKeyInfo of a Curve25519 private `key` (released here) of `kind`.
fn public_der_25519(key Ptr[EvpPkey], kind Int) Bytes! {
	pub_raw := malloc(32)

	if pub_raw == null {
		EVP_PKEY_free(key)
		return error(crypto_invalid_input())
	}

	var n CSize = 32
	is_ok := EVP_PKEY_get_raw_public_key(key, pub_raw, pointer_to(n)) == 1
	EVP_PKEY_free(key)

	if not is_ok {
		free(pub_raw)
		return error(crypto_invalid_input())
	}

	pub_bytes := crypto_bytes_from(pub_raw, n.to_int() or 0)
	free(pub_raw)

	var out = BytesBuilder()
	append_spki_25519_prefix(out, if kind == K_X25519 { 0x6e } else { 0x70 })
	out.append_bytes(pub_bytes)
	return ok(out.build())
}

// The ECDSA signature of `digest` under `key`, which stays the caller's.
fn ec_sign_digest(key Ptr[EvpPkey], digest Bytes) Bytes! {
	sig_buf := malloc(to_csize(EC_SIG_MAX))
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest.is_empty() or sig_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		free_opt(sig_buf)
		return error(crypto_invalid_input())
	}

	var sn CSize = to_csize(EC_SIG_MAX)
	is_ok := (
		EVP_PKEY_sign_init(ctx) == 1
		and EVP_PKEY_sign(
			ctx,
			sig_buf,
			pointer_to(sn),
			bytes_ptr(digest),
			to_csize(digest.length()),
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)

	if not is_ok {
		free(sig_buf)
		return error(crypto_invalid_input())
	}

	out := crypto_bytes_from(sig_buf, sn.to_int() or 0)
	free(sig_buf)
	return ok(out)
}

fn ec_verify_digest(key Ptr[EvpPkey], digest, signature Bytes) Bool {
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest.is_empty() or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		return false
	}

	is_ok := (
		EVP_PKEY_verify_init(ctx) == 1
		and EVP_PKEY_verify(
			ctx,
			bytes_ptr(signature),
			to_csize(signature.length()),
			bytes_ptr(digest),
			to_csize(digest.length()),
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	return is_ok
}

// The shared secret of `a` and `b`, both released here.
fn ecdh_derive(a, b Ptr[EvpPkey]) Bytes! {
	secret_buf := malloc(to_csize(ECDH_SECRET_MAX))
	ctx := EVP_PKEY_CTX_new(a, null)

	if secret_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(a)
		EVP_PKEY_free(b)
		free_opt(secret_buf)
		return error(crypto_invalid_input())
	}

	var n CSize = to_csize(ECDH_SECRET_MAX)
	is_ok := (
		EVP_PKEY_derive_init(ctx) == 1
		and EVP_PKEY_derive_set_peer(ctx, b) == 1
		and EVP_PKEY_derive(ctx, secret_buf, pointer_to(n)) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(a)
	EVP_PKEY_free(b)

	if not is_ok {
		OPENSSL_cleanse(secret_buf, to_csize(ECDH_SECRET_MAX))
		free(secret_buf)
		return error(crypto_invalid_input())
	}

	out := crypto_bytes_from(secret_buf, n.to_int() or 0)
	OPENSSL_cleanse(secret_buf, to_csize(ECDH_SECRET_MAX))
	free(secret_buf)
	return ok(out)
}
