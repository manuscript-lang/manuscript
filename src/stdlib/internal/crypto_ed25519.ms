// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	crypto_bytes_from,
	crypto_invalid_input,
	to_cint,
	to_csize from "@std/internal/crypto.ms",
)

extern type EvpPkey

extern type EvpMd

extern type EvpMdCtx

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn EVP_MD_CTX_new() Ptr[EvpMdCtx]?

extern fn EVP_MD_CTX_free(ctx Ptr[EvpMdCtx]?) Void

extern fn EVP_PKEY_new_raw_private_key(
	key_type CInt,
	impl Ptr[Void]?,
	priv ConstPtr[Void],
	len CSize,
) Ptr[EvpPkey]?

extern fn EVP_PKEY_new_raw_public_key(
	key_type CInt,
	impl Ptr[Void]?,
	pub ConstPtr[Void],
	len CSize,
) Ptr[EvpPkey]?

extern fn EVP_PKEY_get_raw_public_key(
	pkey Ptr[EvpPkey],
	pub Ptr[Void],
	len Ptr[CSize],
) CInt

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn EVP_DigestSignInit(
	ctx Ptr[EvpMdCtx],
	pctx Ptr[Ptr[Void]?]?,
	md Ptr[EvpMd]?,
	impl Ptr[Void]?,
	pkey Ptr[EvpPkey],
) CInt

extern fn EVP_DigestSign(
	ctx Ptr[EvpMdCtx],
	sig Ptr[Void],
	siglen Ptr[CSize],
	tbs ConstPtr[Void],
	tbslen CSize,
) CInt

extern fn EVP_DigestVerifyInit(
	ctx Ptr[EvpMdCtx],
	pctx Ptr[Ptr[Void]?]?,
	md Ptr[EvpMd]?,
	impl Ptr[Void]?,
	pkey Ptr[EvpPkey],
) CInt

extern fn EVP_DigestVerify(
	ctx Ptr[EvpMdCtx],
	sig ConstPtr[Void],
	siglen CSize,
	tbs ConstPtr[Void],
	tbslen CSize,
) CInt

EVP_PKEY_ED25519 := 1087

export fn crypto_sign(seed, data Bytes) Bytes! {
	if seed.length() != 32 { return error(crypto_invalid_input()) }

	key := EVP_PKEY_new_raw_private_key(
		to_cint(EVP_PKEY_ED25519),
		null,
		bytes_ptr(seed),
		32,
	)
	ctx := if key != null { EVP_MD_CTX_new() } else { null }
	sig_buf := malloc(64)

	if key == null or ctx == null or sig_buf == null {
		EVP_MD_CTX_free(ctx)
		EVP_PKEY_free(key)
		if sig_buf != null { free(sig_buf) }
		return error(crypto_invalid_input())
	}

	var n CSize = 64
	is_ok := (
		EVP_DigestSignInit(ctx, null, null, null, key) != 0
		and EVP_DigestSign(
			ctx,
			sig_buf,
			pointer_to(n),
			bytes_ptr(data),
			to_csize(data.length()),
		) != 0
	)
	EVP_MD_CTX_free(ctx)
	EVP_PKEY_free(key)

	if not is_ok {
		free(sig_buf)
		return error(crypto_invalid_input())
	}

	out := crypto_bytes_from(sig_buf, n.to_int() or 0)
	free(sig_buf)
	return ok(out)
}

export fn crypto_public_key(seed Bytes) Bytes! {
	if seed.length() != 32 { return error(crypto_invalid_input()) }

	key := EVP_PKEY_new_raw_private_key(
		to_cint(EVP_PKEY_ED25519),
		null,
		bytes_ptr(seed),
		32,
	)
	pub_buf := malloc(32)

	if key == null or pub_buf == null {
		EVP_PKEY_free(key)
		if pub_buf != null { free(pub_buf) }
		return error(crypto_invalid_input())
	}

	var n CSize = 32
	is_ok := EVP_PKEY_get_raw_public_key(key, pub_buf, pointer_to(n)) != 0
	EVP_PKEY_free(key)

	if not is_ok {
		free(pub_buf)
		return error(crypto_invalid_input())
	}

	out := crypto_bytes_from(pub_buf, n.to_int() or 0)
	free(pub_buf)
	return ok(out)
}

export fn crypto_verify(key, data, signature Bytes) Bool {
	if key.length() != 32 or signature.length() != 64 { return false }

	pkey := EVP_PKEY_new_raw_public_key(
		to_cint(EVP_PKEY_ED25519),
		null,
		bytes_ptr(key),
		32,
	)
	ctx := if pkey != null { EVP_MD_CTX_new() } else { null }

	if pkey == null or ctx == null {
		EVP_MD_CTX_free(ctx)
		EVP_PKEY_free(pkey)
		return false
	}

	is_ok := (
		EVP_DigestVerifyInit(ctx, null, null, null, pkey) != 0
		and EVP_DigestVerify(
			ctx,
			bytes_ptr(signature),
			64,
			bytes_ptr(data),
			to_csize(data.length()),
		) == 1
	)
	EVP_MD_CTX_free(ctx)
	EVP_PKEY_free(pkey)
	return is_ok
}
