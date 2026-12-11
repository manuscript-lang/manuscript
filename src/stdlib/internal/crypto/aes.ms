// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	to_csize from "@std/internal/c/int.ms",
	crypto_bytes_from,
	crypto_failed,
	free_opt,
	to_cint_count from "@std/internal/crypto/crypto.ms",
	auth_failed, invalid_input from "@std/internal/runtime/errors.ms",
)

extern type EvpCipher

extern type EvpCipherCtx

// ms: allow MSL143 malloc returns memory with no C type
extern fn malloc(size CSize) Ptr[Void]?

// ms: allow MSL143 calloc returns memory with no C type
extern fn calloc(count, size CSize) Ptr[Void]?

// ms: allow MSL143 free takes memory of any C type
extern fn free(ptr Ptr[Void]) Void

// ms: allow MSL143 memcpy copies memory of any C type
extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn OPENSSL_cleanse(ptr Ptr[Void], len CSize) Void

extern fn EVP_aes_128_cbc() Ptr[EvpCipher]?

extern fn EVP_aes_192_cbc() Ptr[EvpCipher]?

extern fn EVP_aes_256_cbc() Ptr[EvpCipher]?

extern fn EVP_aes_128_ctr() Ptr[EvpCipher]?

extern fn EVP_aes_192_ctr() Ptr[EvpCipher]?

extern fn EVP_aes_256_ctr() Ptr[EvpCipher]?

extern fn EVP_aes_128_gcm() Ptr[EvpCipher]?

extern fn EVP_aes_192_gcm() Ptr[EvpCipher]?

extern fn EVP_aes_256_gcm() Ptr[EvpCipher]?

extern fn EVP_CIPHER_CTX_new() Ptr[EvpCipherCtx]?

extern fn EVP_CIPHER_CTX_free(ctx Ptr[EvpCipherCtx]?) Void

extern fn EVP_EncryptInit_ex(
	ctx Ptr[EvpCipherCtx], cipher Ptr[EvpCipher], impl Ptr[Void]?, key,
	iv ConstPtr[Void]
) CInt

extern fn EVP_EncryptUpdate(
	ctx Ptr[EvpCipherCtx], out Ptr[Void]?, outl Ptr[CInt]?, in_data ConstPtr[Void],
	inl CInt
) CInt

extern fn EVP_EncryptFinal_ex(
	ctx Ptr[EvpCipherCtx], out Ptr[Void], outl Ptr[CInt]?
) CInt

extern fn EVP_DecryptInit_ex(
	ctx Ptr[EvpCipherCtx], cipher Ptr[EvpCipher], impl Ptr[Void]?, key,
	iv ConstPtr[Void]
) CInt

extern fn EVP_DecryptUpdate(
	ctx Ptr[EvpCipherCtx], out Ptr[Void]?, outl Ptr[CInt]?, in_data ConstPtr[Void],
	inl CInt
) CInt

extern fn EVP_DecryptFinal_ex(
	ctx Ptr[EvpCipherCtx], out Ptr[Void], outl Ptr[CInt]?
) CInt

extern fn EVP_CIPHER_CTX_ctrl(ctx Ptr[EvpCipherCtx], cmd, p1 CInt, p2 Ptr[Void]?) CInt

extern fn EVP_CIPHER_CTX_set_padding(ctx Ptr[EvpCipherCtx], pad CInt) CInt

EVP_CTRL_AEAD_GET_TAG UInt := 16
EVP_CTRL_AEAD_SET_TAG UInt := 17
AES_CHUNK_MAX UInt := 1048576
GCM_TAG UInt := 16

export fn crypto_seal(key, nonce, data, aad &Bytes) Bytes! {
	data_len := data.length()
	if (not aes_key_ok(key) or nonce.length() != 12 or data_len > 68719476704) {
		return error(invalid_input())
	}

	run := aes_run_new(
		aes_gcm_cipher(key.length()), if data_len > 0 { data_len } else { 1 }
	)
	tail := malloc(to_csize(GCM_TAG))

	if run == null or tail == null {
		aes_run_discard(run)
		free_opt(tail)
		return error(invalid_input())
	}

	is_ok := gcm_seal(run, key, nonce, aad, data) and gcm_seal_tag(run, tail)
	EVP_CIPHER_CTX_free(run.ctx)

	if not is_ok {
		free(run.buf)
		free(tail)
		return error(invalid_input())
	}

	var out = BytesBuilder()
	if data_len > 0 {
		out.append_bytes(crypto_bytes_from(run.buf, data_len))
	}
	out.append_bytes(crypto_bytes_from(tail, GCM_TAG))
	free(run.buf)
	free(tail)
	return ok(out.build())
}

export fn crypto_open(key, nonce, data, aad &Bytes) Bytes! {
	if not aes_key_ok(key) or nonce.length() != 12 {
		return error(invalid_input())
	}
	if data.length() < GCM_TAG { return error(auth_failed()) }

	len := data.length() - GCM_TAG
	run := aes_run_new(aes_gcm_cipher(key.length()), if len > 0 { len } else { 1 })
	tag := calloc(to_csize(GCM_TAG), to_csize(1))

	if run == null or tag == null {
		aes_run_discard(run)
		free_opt(tag)
		return error(auth_failed())
	}

	void memcpy(tag, bytes_ptr(data.view(len, len + GCM_TAG)), to_csize(GCM_TAG))

	is_ok := (
		gcm_open(run, key, nonce, aad, data.view(0, len)) and gcm_open_tag(run, tag)
	)
	free(tag)

	if not is_ok {
		aes_run_free(run, true)
		return error(auth_failed())
	}

	out := if len > 0 { crypto_bytes_from(run.buf, len) } else { Bytes([]) }
	aes_run_free(run, true)
	return ok(out)
}

export fn crypto_aes_ctr(key, iv, data &Bytes) Bytes! {
	if not aes_key_ok(key) or iv.length() != 16 { return error(invalid_input()) }
	if data.is_empty() { return ok(Bytes([])) }

	chunk_cap := if data.length() > AES_CHUNK_MAX { AES_CHUNK_MAX } else { data.length() }
	run := aes_run_new(aes_ctr_cipher(key.length()), chunk_cap)
	if run == null { return error(crypto_failed()) }

	out := aes_ctr_run(run, key, iv, data)
	aes_run_free(run, false)
	if out != null { return ok(out) }

	return error(crypto_failed())
}

export fn crypto_aes_cbc_encrypt(key, iv, data &Bytes) Bytes! {
	if not aes_key_ok(key) or iv.length() != 16 { return error(invalid_input()) }

	chunk_cap := if data.length() > AES_CHUNK_MAX { AES_CHUNK_MAX } else { if data.length() > 0 { data.length() } else { 16 } }
	run := aes_run_new(aes_cbc_cipher(key.length()), chunk_cap + 16)
	if run == null { return error(crypto_failed()) }

	out := aes_cbc_run(run, key, iv, data, false)
	aes_run_free(run, false)
	if out != null { return ok(out) }

	return error(crypto_failed())
}

export fn crypto_aes_cbc_decrypt(key, iv, data &Bytes) Bytes! {
	data_len := data.length()
	if (not aes_key_ok(key) or iv.length() != 16 or data_len == 0 or data_len % 16 != 0) {
		return error(invalid_input())
	}

	chunk_cap := if data_len > AES_CHUNK_MAX { AES_CHUNK_MAX } else { data_len }
	run := aes_run_new(aes_cbc_cipher(key.length()), chunk_cap)
	if run == null { return error(crypto_failed()) }

	plain := aes_cbc_run(run, key, iv, data, true)
	aes_run_free(run, true)
	if plain == null { return error(crypto_failed()) }

	return pkcs7_unpad(plain, data_len)
}

// A cipher, its context, and the output buffer (`cap` bytes) one AES call works in.
type AesRun {
	cipher Ptr[EvpCipher]
	ctx Ptr[EvpCipherCtx]
	buf Ptr[Void]
	cap UInt
}

fn aes_key_ok(key &Bytes) Bool {
	klen := key.length()
	return klen == 16 or klen == 24 or klen == 32
}

fn aes_gcm_cipher(key_len UInt) Ptr[EvpCipher]? {
	if key_len == 16 { return EVP_aes_128_gcm() }
	if key_len == 24 { return EVP_aes_192_gcm() }

	return EVP_aes_256_gcm()
}

fn aes_ctr_cipher(key_len UInt) Ptr[EvpCipher]? {
	if key_len == 16 { return EVP_aes_128_ctr() }
	if key_len == 24 { return EVP_aes_192_ctr() }

	return EVP_aes_256_ctr()
}

fn aes_cbc_cipher(key_len UInt) Ptr[EvpCipher]? {
	if key_len == 16 { return EVP_aes_128_cbc() }
	if key_len == 24 { return EVP_aes_192_cbc() }

	return EVP_aes_256_cbc()
}

// A context and a `cap`-byte buffer for `cipher`, or null (with nothing left allocated)
// when any is missing.
fn aes_run_new(cipher Ptr[EvpCipher]?, cap UInt) AesRun? {
	ctx := EVP_CIPHER_CTX_new()
	buf := malloc(to_csize(cap))

	if cipher == null or ctx == null or buf == null {
		EVP_CIPHER_CTX_free(ctx)
		free_opt(buf)
		return null
	}

	return AesRun(cipher: cipher, ctx: ctx, buf: buf, cap: cap)
}

fn aes_run_free(run &AesRun, wipe Bool) Void {
	EVP_CIPHER_CTX_free(run.ctx)
	if wipe { OPENSSL_cleanse(run.buf, to_csize(run.cap)) }
	free(run.buf)
}

// Releases the run when there is one.
fn aes_run_discard(run &AesRun?) Void {
	if run != null { aes_run_free(run, false) }
}

fn cipher_init(run &AesRun, key, iv &Bytes, dec Bool) Bool {
	if dec {
		return (
			EVP_DecryptInit_ex(
				run.ctx, run.cipher, null, bytes_ptr(key), bytes_ptr(iv)
			) != 0
		)
	}
	return (
		EVP_EncryptInit_ex(
			run.ctx, run.cipher, null, bytes_ptr(key), bytes_ptr(iv)
		) != 0
	)
}

// One update over `input` into `buf`: the bytes produced, or null on failure.
fn cipher_update(ctx Ptr[EvpCipherCtx], buf Ptr[Void]?, input &Bytes, dec Bool) UInt? {
	var n CInt = 0
	ret := if dec {
		EVP_DecryptUpdate(
			ctx, buf, pointer_to(n), bytes_ptr(input), to_cint_count(input.length())
		)
	} else {
		EVP_EncryptUpdate(
			ctx, buf, pointer_to(n), bytes_ptr(input), to_cint_count(input.length())
		)
	}
	if ret == 0 { return null }

	return n.to_int().to_uint64() or 0
}

// The last block into `buf`: the bytes produced, or null on failure.
fn cipher_final(run &AesRun, dec Bool) UInt? {
	var n CInt = 0
	ret := if dec {
		EVP_DecryptFinal_ex(run.ctx, run.buf, pointer_to(n))
	} else {
		EVP_EncryptFinal_ex(run.ctx, run.buf, pointer_to(n))
	}
	if ret == 0 { return null }

	return n.to_int().to_uint64() or 0
}

// Runs `data` through the context in AES_CHUNK_MAX pieces and appends the output to
// `out`; false on failure.
fn cipher_stream(run &AesRun, data &Bytes, dec Bool, var out &BytesBuilder) Bool {
	var at UInt = 0

	while at < data.length() {
		rem := data.length() - at
		take := if rem > AES_CHUNK_MAX { AES_CHUNK_MAX } else { rem }
		got := cipher_update(run.ctx, run.buf, data.view(at, at + take), dec)
		if got == null { return false }

		if got > 0 { out.append_bytes(crypto_bytes_from(run.buf, got)) }
		at += take
	}

	return true
}

fn aes_ctr_run(run &AesRun, key, iv, data &Bytes) Bytes? {
	if not cipher_init(run, key, iv, false) { return null }

	if data.length() <= run.cap {
		if cipher_update(run.ctx, run.buf, data, false) == null { return null }
		return crypto_bytes_from(run.buf, data.length())
	}

	var out = BytesBuilder()
	if not cipher_stream(run, data, false, out) { return null }

	return out.build()
}

fn aes_cbc_run(run &AesRun, key, iv, data &Bytes, dec Bool) Bytes? {
	if not cipher_init(run, key, iv, dec) { return null }

	if dec { void EVP_CIPHER_CTX_set_padding(run.ctx, 0) }

	var out = BytesBuilder()
	if not cipher_stream(run, data, dec, out) { return null }

	got := cipher_final(run, dec)
	if got == null { return null }

	if got > 0 { out.append_bytes(crypto_bytes_from(run.buf, got)) }
	return out.build()
}

// The associated data of a GCM run: `aad` goes through the update with no output.
fn gcm_aad(run &AesRun, aad &Bytes, dec Bool) Bool {
	if aad.is_empty() { return true }
	return cipher_update(run.ctx, null, aad, dec) != null
}

// Starts a GCM seal and encrypts `data` into the run's buffer.
fn gcm_seal(run &AesRun, key, nonce, aad, data &Bytes) Bool {
	if not cipher_init(run, key, nonce, false) { return false }
	if not gcm_aad(run, aad, false) { return false }
	if data.is_empty() { return true }

	return cipher_update(run.ctx, run.buf, data, false) != null
}

// Finishes a GCM seal and reads the tag into `tail`.
fn gcm_seal_tag(run &AesRun, tail Ptr[Void]) Bool {
	var n CInt = 0
	if EVP_EncryptFinal_ex(run.ctx, tail, pointer_to(n)) == 0 { return false }

	return (
		EVP_CIPHER_CTX_ctrl(
			run.ctx, to_cint_count(EVP_CTRL_AEAD_GET_TAG), to_cint_count(GCM_TAG), tail
		) != 0
	)
}

// Starts a GCM open and decrypts `cipher_text` into the run's buffer.
fn gcm_open(run &AesRun, key, nonce, aad, cipher_text &Bytes) Bool {
	if not cipher_init(run, key, nonce, true) { return false }
	if not gcm_aad(run, aad, true) { return false }
	if cipher_text.is_empty() { return true }

	return cipher_update(run.ctx, run.buf, cipher_text, true) != null
}

// Sets the expected tag and finishes the GCM open; `tag` doubles as the final output
// buffer.
fn gcm_open_tag(run &AesRun, tag Ptr[Void]) Bool {
	if (
		EVP_CIPHER_CTX_ctrl(
			run.ctx, to_cint_count(EVP_CTRL_AEAD_SET_TAG), to_cint_count(GCM_TAG), tag
		) == 0
	) {
		return false
	}

	var n CInt = 0
	return EVP_DecryptFinal_ex(run.ctx, tag, pointer_to(n)) > 0
}

// The plaintext of a CBC decryption without its PKCS#7 padding, or an error when the
// padding is not valid
fn pkcs7_unpad(plain &Bytes, data_len UInt) Bytes! {
	if plain.length() != data_len { return error(auth_failed()) }

	pad := plain.get(data_len - 1).to_uint64()
	if pad == 0 or pad > 16 or pad > data_len { return error(auth_failed()) }

	var i UInt = 0

	while i < pad {
		if plain.get(data_len - 1 - i).to_uint64() != pad {
			return error(auth_failed())
		}

		i += 1
	}

	if pad == data_len { return ok(Bytes([])) }

	return plain.slice(0, data_len - pad)
}
