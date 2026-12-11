// ms: allow_effect ffi

// Signing and verifying with an EVP key: Ed25519 keys sign the message itself; EC and
// RSA keys hash it with the given digest inside the same OpenSSL call.

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	memory_prefix, scratch from "@std/internal/c/bytes.ms",
	count_of, to_cint, to_csize from "@std/internal/c/int.ms",
	EvpMd from "@std/internal/crypto/crypto.ms",
	EvpPkey, Engine from "@std/internal/crypto/ossl.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

extern type EvpMdCtx

extern type EvpPkeyCtx

extern fn EVP_MD_CTX_new() Ptr[EvpMdCtx]?

extern fn EVP_MD_CTX_free(ctx Ptr[EvpMdCtx]?) Void

extern fn EVP_PKEY_new_raw_private_key(
	key_type CInt, impl Ptr[Engine]?, priv ConstPtr[UInt8], len CSize
) Ptr[EvpPkey]?

extern fn EVP_PKEY_new_raw_public_key(
	key_type CInt, impl Ptr[Engine]?, pub ConstPtr[UInt8], len CSize
) Ptr[EvpPkey]?

extern fn EVP_PKEY_get_raw_public_key(
	pkey Ptr[EvpPkey], pub Ptr[UInt8], len Ptr[CSize]
) CInt

extern fn EVP_PKEY_get_size(pkey Ptr[EvpPkey]) CInt

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn EVP_DigestSignInit(
	ctx Ptr[EvpMdCtx], pctx Ptr[Ptr[EvpPkeyCtx]?]?, md Ptr[EvpMd]?, impl Ptr[Engine]?,
	pkey Ptr[EvpPkey]
) CInt

extern fn EVP_DigestSign(
	ctx Ptr[EvpMdCtx], sig Ptr[UInt8], siglen Ptr[CSize], tbs ConstPtr[UInt8],
	tbslen CSize
) CInt

extern fn EVP_DigestVerifyInit(
	ctx Ptr[EvpMdCtx], pctx Ptr[Ptr[EvpPkeyCtx]?]?, md Ptr[EvpMd]?, impl Ptr[Engine]?,
	pkey Ptr[EvpPkey]
) CInt

extern fn EVP_DigestVerify(
	ctx Ptr[EvpMdCtx], sig ConstPtr[UInt8], siglen CSize, tbs ConstPtr[UInt8],
	tbslen CSize
) CInt

extern fn EVP_PKEY_CTX_set_rsa_padding(ctx Ptr[EvpPkeyCtx], pad CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_pss_saltlen(ctx Ptr[EvpPkeyCtx], saltlen CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_mgf1_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

// How a signature is made: `md` hashes the message (null for Ed25519), and `pad` is
// the RSA padding (`PAD_NONE` for other keys).
export type SignSpec {
	pad Int
	md Ptr[EvpMd]?
}

export PAD_NONE := 0
export PAD_PKCS1 := 1
export PAD_PSS := 6
RSA_PSS_SALTLEN_DIGEST := -1

// The signature of `data` under `key`, which stays the caller's.
export fn digest_sign(key Ptr[EvpPkey], spec &SignSpec, data &Bytes) Bytes! {
	max_sig := count_of(EVP_PKEY_get_size(key).to_int())
	ctx := EVP_MD_CTX_new()

	if max_sig == 0 or ctx == null {
		EVP_MD_CTX_free(ctx)
		return error(invalid_input())
	}

	sig := scratch(max_sig)
	var n CSize = to_csize(max_sig)
	var pctx Ptr[EvpPkeyCtx]? = null
	is_ok := (
		EVP_DigestSignInit(ctx, pointer_to(pctx), spec.md, null, key) == 1
		and configure(pctx, spec)
		and EVP_DigestSign(
			ctx, sig.pointer(), pointer_to(n), bytes_ptr(data), to_csize(data.length())
		) == 1
	)
	EVP_MD_CTX_free(ctx)
	if not is_ok { return error(invalid_input()) }

	return ok(memory_prefix(sig, n))
}

// Whether `signature` signs `data` under `key`, which stays the caller's.
export fn digest_verify(key Ptr[EvpPkey], spec &SignSpec, data, signature &Bytes) Bool {
	ctx := EVP_MD_CTX_new()
	if ctx == null { return false }

	var pctx Ptr[EvpPkeyCtx]? = null
	is_ok := (
		EVP_DigestVerifyInit(ctx, pointer_to(pctx), spec.md, null, key) == 1
		and configure(pctx, spec)
		and EVP_DigestVerify(
			ctx, bytes_ptr(signature), to_csize(signature.length()), bytes_ptr(data),
			to_csize(data.length())
		) == 1
	)
	EVP_MD_CTX_free(ctx)
	return is_ok
}

// Sets the RSA padding of `pctx`, and for PSS a digest-length salt and MGF1 with the
// message digest.
fn configure(pctx Ptr[EvpPkeyCtx]?, spec &SignSpec) Bool {
	if spec.pad == PAD_NONE { return true }
	if pctx == null { return false }
	if EVP_PKEY_CTX_set_rsa_padding(pctx, to_cint(spec.pad)) != 1 { return false }
	if spec.pad != PAD_PSS { return true }

	md := spec.md
	return (
		md != null
		and EVP_PKEY_CTX_set_rsa_pss_saltlen(
			pctx, to_cint(RSA_PSS_SALTLEN_DIGEST)
		) == 1
		and EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, md) == 1
	)
}

EVP_PKEY_ED25519 := 1087

export fn crypto_sign(seed, data &Bytes) Bytes! {
	if seed.length() != 32 { return error(invalid_input()) }

	key := EVP_PKEY_new_raw_private_key(
		to_cint(EVP_PKEY_ED25519), null, bytes_ptr(seed), 32
	)
	if key == null { return error(invalid_input()) }

	out := digest_sign(key, SignSpec(md: null, pad: PAD_NONE), data)
	EVP_PKEY_free(key)
	return out
}

export fn crypto_public_key(seed &Bytes) Bytes! {
	if seed.length() != 32 { return error(invalid_input()) }

	key := EVP_PKEY_new_raw_private_key(
		to_cint(EVP_PKEY_ED25519), null, bytes_ptr(seed), 32
	)
	if key == null { return error(invalid_input()) }

	public := scratch(32)
	var n CSize = 32
	is_ok := EVP_PKEY_get_raw_public_key(key, public.pointer(), pointer_to(n)) != 0
	EVP_PKEY_free(key)
	if not is_ok { return error(invalid_input()) }

	return ok(memory_prefix(public, n))
}

export fn crypto_verify(key, data, signature &Bytes) Bool {
	if key.length() != 32 or signature.length() != 64 { return false }

	pkey := EVP_PKEY_new_raw_public_key(
		to_cint(EVP_PKEY_ED25519), null, bytes_ptr(key), 32
	)
	if pkey == null { return false }

	is_ok := digest_verify(pkey, SignSpec(md: null, pad: PAD_NONE), data, signature)
	EVP_PKEY_free(pkey)
	return is_ok
}
