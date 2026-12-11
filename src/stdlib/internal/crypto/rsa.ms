// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",

	memory_prefix, scratch from "@std/internal/c/bytes.ms",
	count_of, to_cint, to_csize from "@std/internal/c/int.ms",
	EvpMd, alg_index, md_of, secret_memory from "@std/internal/crypto/crypto.ms",
	EvpPkey,
	K_RSA,
	export_generated,
	parse_private,
	parse_public from "@std/internal/crypto/key.ms",
	PAD_PKCS1,
	PAD_PSS,
	SignSpec,
	digest_sign,
	digest_verify from "@std/internal/crypto/sign.ms",
	auth_failed, invalid_input, unsupported from "@std/internal/runtime/errors.ms",
	EvpPkey, Engine, OsslLibCtx from "@std/internal/crypto/ossl.ms",
)

extern type EvpPkeyCtx

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn EVP_PKEY_get_size(pkey Ptr[EvpPkey]) CInt

extern fn EVP_PKEY_CTX_new(pkey Ptr[EvpPkey], impl Ptr[Engine]?) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_new_from_name(
	libctx Ptr[OsslLibCtx]?, name ConstPtr[UInt8], propq ConstPtr[UInt8]?
) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_free(ctx Ptr[EvpPkeyCtx]?) Void

extern fn EVP_PKEY_keygen_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_generate(ctx Ptr[EvpPkeyCtx], ppkey Ptr[Ptr[EvpPkey]?]) CInt

extern fn EVP_PKEY_encrypt_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_encrypt(
	ctx Ptr[EvpPkeyCtx], out Ptr[UInt8], outlen Ptr[CSize], in_data ConstPtr[UInt8],
	inlen CSize
) CInt

extern fn EVP_PKEY_decrypt_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_decrypt(
	ctx Ptr[EvpPkeyCtx], out Ptr[UInt8], outlen Ptr[CSize], in_data ConstPtr[UInt8],
	inlen CSize
) CInt

extern fn EVP_PKEY_CTX_set_rsa_keygen_bits(ctx Ptr[EvpPkeyCtx], bits CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_padding(ctx Ptr[EvpPkeyCtx], pad CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_mgf1_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_CTX_set_rsa_oaep_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_public_check(ctx Ptr[EvpPkeyCtx]) CInt

RSA_PKCS1_OAEP_PADDING := 4

export fn crypto_rsa_generate(bits Int) Bytes! {
	if bits < 2048 or bits > 8192 { return error(invalid_input()) }

	ctx := EVP_PKEY_CTX_new_from_name(null, bytes_ptr("RSA\u{0000}".view_bytes()), null)
	if ctx == null { return error(invalid_input()) }

	var key Ptr[EvpPkey]? = null
	gen_ok := (
		EVP_PKEY_keygen_init(ctx) == 1
		and EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, to_cint(bits)) > 0
		and EVP_PKEY_generate(ctx, pointer_to(key)) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	return export_generated(key, gen_ok)
}

export fn crypto_rsa_sign(private_key &Bytes, alg HashAlgorithm, data &Bytes) Bytes! {
	return rsa_sign_with(private_key, alg, data, false)
}

export fn crypto_rsa_sign_pss(
	private_key &Bytes, alg HashAlgorithm, data &Bytes
) Bytes! {
	return rsa_sign_with(private_key, alg, data, true)
}

export fn crypto_rsa_verify(
	public_key &Bytes, alg HashAlgorithm, data, signature &Bytes
) Bool {
	return rsa_verify_with(public_key, alg, data, signature, false)
}

export fn crypto_rsa_verify_pss(
	public_key &Bytes, alg HashAlgorithm, data, signature &Bytes
) Bool {
	return rsa_verify_with(public_key, alg, data, signature, true)
}

export fn crypto_rsa_encrypt(
	public_key &Bytes, alg HashAlgorithm, message &Bytes
) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(unsupported()) }

	key := rsa_public(public_key)
	if key == null { return error(invalid_input()) }

	max_out := count_of(EVP_PKEY_get_size(key).to_int())
	ctx := oaep_ctx(key, md, true)

	if ctx == null or max_out == 0 {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		return error(invalid_input())
	}

	buf := scratch(max_out)
	var n CSize = to_csize(max_out)
	is_ok := (
		EVP_PKEY_encrypt(
			ctx, buf.pointer(), pointer_to(n), bytes_ptr(message),
			to_csize(message.length())
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)
	if not is_ok { return error(invalid_input()) }

	return ok(memory_prefix(buf, n))
}

export fn crypto_rsa_decrypt(
	private_key &Bytes, alg HashAlgorithm, ciphertext &Bytes
) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(unsupported()) }

	key := rsa_private(private_key)
	if key == null { return error(invalid_input()) }

	max_out := count_of(EVP_PKEY_get_size(key).to_int())
	ctx := oaep_ctx(key, md, false)

	if ctx == null or max_out == 0 {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		return error(auth_failed())
	}

	plain := secret_memory(max_out)
	var n CSize = to_csize(max_out)
	is_ok := (
		EVP_PKEY_decrypt(
			ctx, plain.memory.pointer(), pointer_to(n), bytes_ptr(ciphertext),
			to_csize(ciphertext.length())
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)
	if not is_ok { return error(auth_failed()) }

	return ok(memory_prefix(plain.memory, n))
}

fn rsa_private(v &Bytes) Ptr[EvpPkey]? {
	parsed := parse_private(v)

	if parsed.key != null and parsed.kind != K_RSA {
		EVP_PKEY_free(parsed.key)
		return null
	}

	return parsed.key
}

fn rsa_public(v &Bytes) Ptr[EvpPkey]? {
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

fn rsa_sign_with(private_key &Bytes, alg HashAlgorithm, data &Bytes, pss Bool) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(unsupported()) }

	key := rsa_private(private_key)
	if key == null { return error(invalid_input()) }

	out := digest_sign(key, rsa_spec(md, pss), data)
	EVP_PKEY_free(key)
	return out
}

fn rsa_spec(md Ptr[EvpMd], pss Bool) SignSpec {
	return SignSpec(md: md, pad: if pss { PAD_PSS } else { PAD_PKCS1 })
}

fn rsa_verify_with(
	public_key &Bytes, alg HashAlgorithm, data, signature &Bytes, pss Bool
) Bool {
	md := md_of(alg_index(alg))
	if md == null { return false }

	key := rsa_public(public_key)
	if key == null { return false }

	is_ok := digest_verify(key, rsa_spec(md, pss), data, signature)
	EVP_PKEY_free(key)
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
		and EVP_PKEY_CTX_set_rsa_padding(ctx, to_cint(RSA_PKCS1_OAEP_PADDING)) == 1
		and EVP_PKEY_CTX_set_rsa_oaep_md(ctx, md) == 1
		and EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1
	)

	if not is_ok {
		EVP_PKEY_CTX_free(ctx)
		return null
	}

	return ctx
}
