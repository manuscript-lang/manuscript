// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",

	EvpMd,
	alg_index,
	crypto_auth_failed,
	crypto_bytes_from,
	crypto_digest,
	crypto_invalid_input,
	crypto_unsupported,
	free_opt,
	md_of,
	to_cint,
	to_csize from "@std/internal/crypto.ms",
	EvpPkey,
	K_RSA,
	export_generated,
	parse_private,
	parse_public from "@std/internal/crypto_key.ms",
)

extern type EvpPkeyCtx

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn OPENSSL_cleanse(ptr Ptr[Void], len CSize) Void

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn EVP_PKEY_get_size(pkey Ptr[EvpPkey]) CInt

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

extern fn EVP_PKEY_encrypt_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_encrypt(
	ctx Ptr[EvpPkeyCtx],
	out Ptr[Void],
	outlen Ptr[CSize],
	in_data ConstPtr[Void],
	inlen CSize,
) CInt

extern fn EVP_PKEY_decrypt_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_decrypt(
	ctx Ptr[EvpPkeyCtx],
	out Ptr[Void],
	outlen Ptr[CSize],
	in_data ConstPtr[Void],
	inlen CSize,
) CInt

extern fn EVP_PKEY_CTX_set_rsa_keygen_bits(ctx Ptr[EvpPkeyCtx], bits CInt) CInt

extern fn EVP_PKEY_CTX_set_signature_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_CTX_set_rsa_padding(ctx Ptr[EvpPkeyCtx], pad CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_pss_saltlen(ctx Ptr[EvpPkeyCtx], saltlen CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_mgf1_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_CTX_set_rsa_oaep_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_public_check(ctx Ptr[EvpPkeyCtx]) CInt

RSA_PKCS1_PADDING := 1
RSA_PKCS1_OAEP_PADDING := 4
RSA_PKCS1_PSS_PADDING := 6
RSA_PSS_SALTLEN_DIGEST := -1

export fn crypto_rsa_generate(bits Int) Bytes! {
	if bits < 2048 or bits > 8192 { return error(crypto_invalid_input()) }

	ctx := EVP_PKEY_CTX_new_from_name(null, bytes_ptr("RSA\u{0000}".view_bytes()), null)
	if ctx == null { return error(crypto_invalid_input()) }

	var key Ptr[EvpPkey]? = null
	gen_ok := (
		EVP_PKEY_keygen_init(ctx) == 1
		and EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, to_cint(bits)) > 0
		and EVP_PKEY_generate(ctx, pointer_to(key)) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	return export_generated(key, gen_ok)
}

export fn crypto_rsa_sign(private_key Bytes, alg HashAlgorithm, data Bytes) Bytes! {
	return rsa_sign_with(private_key, alg, data, false)
}

export fn crypto_rsa_sign_pss(private_key Bytes, alg HashAlgorithm, data Bytes) Bytes! {
	return rsa_sign_with(private_key, alg, data, true)
}

export fn crypto_rsa_verify(
	public_key Bytes,
	alg HashAlgorithm,
	data,
	signature Bytes,
) Bool {
	return rsa_verify_with(public_key, alg, data, signature, false)
}

export fn crypto_rsa_verify_pss(
	public_key Bytes,
	alg HashAlgorithm,
	data,
	signature Bytes,
) Bool {
	return rsa_verify_with(public_key, alg, data, signature, true)
}

export fn crypto_rsa_encrypt(
	public_key Bytes,
	alg HashAlgorithm,
	message Bytes,
) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(crypto_unsupported()) }

	key := rsa_public(public_key)
	if key == null { return error(crypto_invalid_input()) }

	max_out := EVP_PKEY_get_size(key).to_int()
	ctx := oaep_ctx(key, md, true)
	buf := if max_out > 0 { malloc(to_csize(max_out)) } else { null }

	if ctx == null or buf == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		free_opt(buf)
		return error(crypto_invalid_input())
	}

	var n CSize = to_csize(max_out)
	is_ok := (
		EVP_PKEY_encrypt(
			ctx,
			buf,
			pointer_to(n),
			bytes_ptr(message),
			to_csize(message.length()),
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)

	if not is_ok {
		free(buf)
		return error(crypto_invalid_input())
	}

	out := crypto_bytes_from(buf, n.to_int() or 0)
	free(buf)
	return ok(out)
}

export fn crypto_rsa_decrypt(
	private_key Bytes,
	alg HashAlgorithm,
	ciphertext Bytes,
) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(crypto_unsupported()) }

	key := rsa_private(private_key)
	if key == null { return error(crypto_invalid_input()) }

	max_out := EVP_PKEY_get_size(key).to_int()
	ctx := oaep_ctx(key, md, false)
	buf := if max_out > 0 { malloc(to_csize(max_out)) } else { null }

	if ctx == null or buf == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		free_opt(buf)
		return error(crypto_auth_failed())
	}

	var n CSize = to_csize(max_out)
	is_ok := (
		EVP_PKEY_decrypt(
			ctx,
			buf,
			pointer_to(n),
			bytes_ptr(ciphertext),
			to_csize(ciphertext.length()),
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)

	if not is_ok {
		OPENSSL_cleanse(buf, to_csize(max_out))
		free(buf)
		return error(crypto_auth_failed())
	}

	out := crypto_bytes_from(buf, n.to_int() or 0)
	OPENSSL_cleanse(buf, n)
	free(buf)
	return ok(out)
}

fn rsa_private(v Bytes) Ptr[EvpPkey]? {
	parsed := parse_private(v)

	if parsed.key != null and parsed.kind != K_RSA {
		EVP_PKEY_free(parsed.key)
		return null
	}

	return parsed.key
}

fn rsa_public(v Bytes) Ptr[EvpPkey]? {
	parsed := parse_public(v)
	key := parsed.key

	if key == null or parsed.kind != K_RSA {
		EVP_PKEY_free(key)
		return null
	}

	check := EVP_PKEY_CTX_new(key, null)
	valid := check != null and EVP_PKEY_public_check(check) == 1
	EVP_PKEY_CTX_free(check)

	if not valid {
		EVP_PKEY_free(key)
		return null
	}

	return key
}

fn rsa_sign_with(private_key Bytes, alg HashAlgorithm, data Bytes, pss Bool) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(crypto_unsupported()) }

	key := rsa_private(private_key)
	if key == null { return error(crypto_invalid_input()) }

	out := rsa_sign_digest(key, md, crypto_digest(alg, data), pss)
	EVP_PKEY_free(key)
	return out
}

fn rsa_verify_with(
	public_key Bytes,
	alg HashAlgorithm,
	data,
	signature Bytes,
	pss Bool,
) Bool {
	md := md_of(alg_index(alg))
	if md == null { return false }

	key := rsa_public(public_key)
	if key == null { return false }

	is_ok := rsa_verify_digest(key, md, crypto_digest(alg, data), signature, pss)
	EVP_PKEY_free(key)
	return is_ok
}

// Sets the padding and digest of a sign or verify context, and the PSS salt and mask
// digest when `pss`.
fn rsa_configure(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd], pss Bool) Bool {
	pad := if pss { RSA_PKCS1_PSS_PADDING } else { RSA_PKCS1_PADDING }
	if EVP_PKEY_CTX_set_rsa_padding(ctx, to_cint(pad)) != 1 { return false }
	if EVP_PKEY_CTX_set_signature_md(ctx, md) != 1 { return false }
	if not pss { return true }

	return (
		EVP_PKEY_CTX_set_rsa_pss_saltlen(
			ctx,
			to_cint(RSA_PSS_SALTLEN_DIGEST),
		) == 1
		and EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1
	)
}

// The RSA signature of `digest` under `key`, which stays the caller's.
fn rsa_sign_digest(key Ptr[EvpPkey], md Ptr[EvpMd], digest Bytes, pss Bool) Bytes! {
	max_sig := EVP_PKEY_get_size(key).to_int()
	if max_sig <= 0 { return error(crypto_invalid_input()) }

	sig_buf := malloc(to_csize(max_sig))
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest.is_empty() or sig_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		free_opt(sig_buf)
		return error(crypto_invalid_input())
	}

	var sn CSize = to_csize(max_sig)
	is_ok := (
		EVP_PKEY_sign_init(ctx) == 1
		and rsa_configure(ctx, md, pss)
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

fn rsa_verify_digest(
	key Ptr[EvpPkey],
	md Ptr[EvpMd],
	digest,
	signature Bytes,
	pss Bool,
) Bool {
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest.is_empty() or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		return false
	}

	is_ok := (
		EVP_PKEY_verify_init(ctx) == 1
		and rsa_configure(ctx, md, pss)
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

fn oaep_ctx(key Ptr[EvpPkey], md Ptr[EvpMd], encrypt Bool) Ptr[EvpPkeyCtx]? {
	ctx := EVP_PKEY_CTX_new(key, null)
	if ctx == null { return null }

	init_ret := if encrypt {
		EVP_PKEY_encrypt_init(ctx)
	} else {
		EVP_PKEY_decrypt_init(ctx)
	}
	is_ok := (
		init_ret == 1
		and EVP_PKEY_CTX_set_rsa_padding(
			ctx,
			to_cint(RSA_PKCS1_OAEP_PADDING),
		) == 1
		and EVP_PKEY_CTX_set_rsa_oaep_md(ctx, md) == 1
		and EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1
	)

	if not is_ok {
		EVP_PKEY_CTX_free(ctx)
		return null
	}

	return ctx
}
