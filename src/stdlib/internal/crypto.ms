// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	Curve, HashAlgorithm from "@std/crypto/crypto.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
)

export extern type EvpMd

extern type EvpMdCtx

extern type EvpMac

extern type EvpMacCtx

extern type EvpCipher

extern type EvpCipherCtx

extern type EvpPkey

extern type OsslParamBld

extern type OsslParam

extern fn malloc(size CSize) Ptr[Void]?

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn EVP_md5() Ptr[EvpMd]?

extern fn EVP_sha1() Ptr[EvpMd]?

extern fn EVP_sha224() Ptr[EvpMd]?

extern fn EVP_sha256() Ptr[EvpMd]?

extern fn EVP_sha384() Ptr[EvpMd]?

extern fn EVP_sha512() Ptr[EvpMd]?

extern fn EVP_sha3_256() Ptr[EvpMd]?

extern fn EVP_sha3_384() Ptr[EvpMd]?

extern fn EVP_sha3_512() Ptr[EvpMd]?

extern fn EVP_MD_get_size(md Ptr[EvpMd]) CInt

extern fn EVP_Digest(
	data ConstPtr[Void],
	count CSize,
	md Ptr[Void],
	size Ptr[UInt32]?,
	digest Ptr[EvpMd],
	impl Ptr[Void]?,
) CInt

extern fn EVP_MD_CTX_new() Ptr[EvpMdCtx]?

extern fn EVP_MD_CTX_free(ctx Ptr[EvpMdCtx]?) Void

extern fn EVP_DigestInit_ex(ctx Ptr[EvpMdCtx], digest Ptr[EvpMd], impl Ptr[Void]?) CInt

extern fn EVP_MD_CTX_copy_ex(out, src Ptr[EvpMdCtx]) CInt

extern fn EVP_DigestUpdate(ctx Ptr[EvpMdCtx], data ConstPtr[Void], count CSize) CInt

extern fn EVP_DigestFinal_ex(ctx Ptr[EvpMdCtx], md Ptr[Void], size Ptr[UInt32]?) CInt

extern fn EVP_Q_mac(
	libctx Ptr[Void]?,
	name ConstPtr[Void],
	propq ConstPtr[Void]?,
	subalg ConstPtr[Void],
	params Ptr[OsslParam]?,
	key ConstPtr[Void],
	keylen CSize,
	data ConstPtr[Void],
	datalen CSize,
	out Ptr[Void],
	outsize CSize,
	outlen Ptr[CSize]?,
) Ptr[Void]?

extern fn EVP_MAC_fetch(
	libctx Ptr[Void]?,
	algorithm ConstPtr[Void],
	properties ConstPtr[Void]?,
) Ptr[EvpMac]?

extern fn EVP_MAC_free(mac Ptr[EvpMac]?) Void

extern fn EVP_MAC_CTX_new(mac Ptr[EvpMac]) Ptr[EvpMacCtx]?

extern fn EVP_MAC_CTX_free(ctx Ptr[EvpMacCtx]?) Void

extern fn EVP_MAC_CTX_dup(src Ptr[EvpMacCtx]) Ptr[EvpMacCtx]?

extern fn EVP_MAC_init(
	ctx Ptr[EvpMacCtx],
	key ConstPtr[Void],
	keylen CSize,
	params Ptr[OsslParam]?,
) CInt

extern fn EVP_MAC_update(ctx Ptr[EvpMacCtx], data ConstPtr[Void], datalen CSize) CInt

extern fn EVP_MAC_final(
	ctx Ptr[EvpMacCtx],
	out Ptr[Void],
	outl Ptr[CSize]?,
	outsize CSize,
) CInt

extern fn OSSL_PARAM_BLD_new() Ptr[OsslParamBld]?

extern fn OSSL_PARAM_BLD_push_utf8_string(
	bld Ptr[OsslParamBld],
	key,
	buf ConstPtr[Void],
	bsize CSize,
) CInt

extern fn OSSL_PARAM_BLD_to_param(bld Ptr[OsslParamBld]) Ptr[OsslParam]?

extern fn OSSL_PARAM_BLD_free(bld Ptr[OsslParamBld]?) Void

extern fn OSSL_PARAM_free(params Ptr[OsslParam]?) Void

extern fn PKCS5_PBKDF2_HMAC(
	pass ConstPtr[Void],
	passlen CInt,
	salt ConstPtr[Void],
	saltlen,
	iter CInt,
	digest Ptr[EvpMd],
	keylen CInt,
	out Ptr[Void],
) CInt

extern fn OPENSSL_cleanse(ptr Ptr[Void], len CSize) Void

extern fn CRYPTO_memcmp(in_a, in_b ConstPtr[Void], len CSize) CInt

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
	ctx Ptr[EvpCipherCtx],
	cipher Ptr[EvpCipher],
	impl Ptr[Void]?,
	key,
	iv ConstPtr[Void],
) CInt

extern fn EVP_EncryptUpdate(
	ctx Ptr[EvpCipherCtx],
	out Ptr[Void]?,
	outl Ptr[CInt]?,
	in_data ConstPtr[Void],
	inl CInt,
) CInt

extern fn EVP_EncryptFinal_ex(
	ctx Ptr[EvpCipherCtx],
	out Ptr[Void],
	outl Ptr[CInt]?,
) CInt

extern fn EVP_DecryptInit_ex(
	ctx Ptr[EvpCipherCtx],
	cipher Ptr[EvpCipher],
	impl Ptr[Void]?,
	key,
	iv ConstPtr[Void],
) CInt

extern fn EVP_DecryptUpdate(
	ctx Ptr[EvpCipherCtx],
	out Ptr[Void]?,
	outl Ptr[CInt]?,
	in_data ConstPtr[Void],
	inl CInt,
) CInt

extern fn EVP_DecryptFinal_ex(
	ctx Ptr[EvpCipherCtx],
	out Ptr[Void],
	outl Ptr[CInt]?,
) CInt

extern fn EVP_CIPHER_CTX_ctrl(ctx Ptr[EvpCipherCtx], cmd, p1 CInt, p2 Ptr[Void]?) CInt

extern fn EVP_CIPHER_CTX_set_padding(ctx Ptr[EvpCipherCtx], pad CInt) CInt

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

EVP_MAX_MD_SIZE := 64
EVP_CTRL_AEAD_GET_TAG := 16
EVP_CTRL_AEAD_SET_TAG := 17
EVP_PKEY_ED25519 := 1087
AES_CHUNK_MAX := 1048576

fn to_csize(n Int) CSize {
	return (if n > 0 { n } else { 0 }).to_uint64() or 0
}

fn to_cint(n Int) CInt {
	return n.to_int32() or 0
}

export fn crypto_invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

export fn crypto_unsupported() Error {
	return Error("operation not supported", kind: "ENOTSUP")
}

export fn crypto_failed() Error {
	return Error("failed", kind: "EIO")
}

export fn crypto_auth_failed() Error {
	return Error("authentication failed", kind: "EAUTH")
}

export fn alg_index(alg HashAlgorithm) Int {
	match alg {
		Md5 => return 0
		Sha1 => return 1
		Sha224 => return 2
		Sha256 => return 3
		Sha384 => return 4
		Sha512 => return 5
		Sha3_256 => return 6
		Sha3_384 => return 7
		Sha3_512 => return 8
	}
}

export fn curve_index(curve Curve) Int {
	match curve {
		P256 => return 0
		P384 => return 1
		P521 => return 2
		X25519 => return 3
	}
}

export fn md_of(index Int) Ptr[EvpMd]? {
	match index {
		0 => return EVP_md5()
		1 => return EVP_sha1()
		2 => return EVP_sha224()
		3 => return EVP_sha256()
		4 => return EVP_sha384()
		5 => return EVP_sha512()
		6 => return EVP_sha3_256()
		7 => return EVP_sha3_384()
		8 => return EVP_sha3_512()
		_ => return null
	}
}

fn md_name_cstr(index Int) String? {
	match index {
		0 => return "MD5\u{0000}"
		1 => return "SHA1\u{0000}"
		2 => return "SHA224\u{0000}"
		3 => return "SHA256\u{0000}"
		4 => return "SHA384\u{0000}"
		5 => return "SHA512\u{0000}"
		6 => return "SHA3-256\u{0000}"
		7 => return "SHA3-384\u{0000}"
		8 => return "SHA3-512\u{0000}"
		_ => return null
	}
}

export fn crypto_digest(alg HashAlgorithm, data Bytes) Bytes {
	md := md_of(alg_index(alg))
	if md == null { return Bytes([]) }

	buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	if buf == null { return Bytes([]) }

	var n UInt32 = 0
	var out = Bytes([])

	if (
		EVP_Digest(
			bytes_ptr(data),
			to_csize(data.length()),
			buf,
			pointer_to(n),
			md,
			null,
		) != 0
	) {
		u8 Ptr[UInt8] := buf
		out = msrt_bytes_from_ptr(u8.as_const(), n.to_int())
	}

	free(buf)
	return out
}

export fn sha1_digest(data Bytes) Bytes {
	return crypto_digest(HashAlgorithm.Sha1, data)
}

export fn crypto_hmac(alg HashAlgorithm, key, data Bytes) Bytes! {
	idx := alg_index(alg)
	name := md_name_cstr(idx)
	if md_of(idx) == null or name == null { return error(crypto_unsupported()) }

	buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	if buf == null { return error(crypto_failed()) }

	var n CSize = 0
	ok_ptr := EVP_Q_mac(
		null,
		bytes_ptr("HMAC\u{0000}".view_bytes()),
		null,
		bytes_ptr(name.view_bytes()),
		null,
		bytes_ptr(key),
		to_csize(key.length()),
		bytes_ptr(data),
		to_csize(data.length()),
		buf,
		to_csize(EVP_MAX_MD_SIZE),
		pointer_to(n),
	)

	if ok_ptr == null {
		free(buf)
		return error(crypto_failed())
	}

	u8 Ptr[UInt8] := buf
	out := msrt_bytes_from_ptr(u8.as_const(), n.to_int() or 0)
	free(buf)
	return ok(out)
}

export fn crypto_derive_key(
	alg HashAlgorithm,
	password,
	salt Bytes,
	iterations,
	length UInt,
) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(crypto_unsupported()) }
	if (iterations <= 0 or iterations > 2147483647 or length <= 0 or length > 1048576) {
		return error(crypto_invalid_input())
	}

	buf := malloc(to_csize(length))
	if buf == null { return error(crypto_failed()) }

	ret := PKCS5_PBKDF2_HMAC(
		bytes_ptr(password),
		to_cint(password.length()),
		bytes_ptr(salt),
		to_cint(salt.length()),
		to_cint(iterations),
		md,
		to_cint(length),
		buf,
	)

	if ret != 1 {
		OPENSSL_cleanse(buf, to_csize(length))
		free(buf)
		return error(crypto_failed())
	}

	u8 Ptr[UInt8] := buf
	out := msrt_bytes_from_ptr(u8.as_const(), length)
	OPENSSL_cleanse(buf, to_csize(length))
	free(buf)
	return ok(out)
}

export fn crypto_hkdf(alg HashAlgorithm, secret, salt, info Bytes, length UInt) Bytes! {
	idx := alg_index(alg)
	md := md_of(idx)
	name := md_name_cstr(idx)
	if md == null or name == null { return error(crypto_unsupported()) }

	size := EVP_MD_get_size(md).to_int()
	if length <= 0 or length > 255 * size { return error(crypto_invalid_input()) }

	prk_raw := calloc(to_csize(EVP_MAX_MD_SIZE), to_csize(1))
	block_raw := calloc(to_csize(EVP_MAX_MD_SIZE), to_csize(1))
	zero_raw := calloc(to_csize(EVP_MAX_MD_SIZE), to_csize(1))

	if prk_raw == null or block_raw == null or zero_raw == null {
		if prk_raw != null { free(prk_raw) }
		if block_raw != null { free(block_raw) }
		if zero_raw != null { free(zero_raw) }
		return error(crypto_failed())
	}

	var prk_len CSize = 0
	prk_ok := if salt.is_empty() {
		EVP_Q_mac(
			null,
			bytes_ptr("HMAC\u{0000}".view_bytes()),
			null,
			bytes_ptr(name.view_bytes()),
			null,
			zero_raw.as_const(),
			to_csize(size),
			bytes_ptr(secret),
			to_csize(secret.length()),
			prk_raw,
			to_csize(EVP_MAX_MD_SIZE),
			pointer_to(prk_len),
		) != null
	} else {
		EVP_Q_mac(
			null,
			bytes_ptr("HMAC\u{0000}".view_bytes()),
			null,
			bytes_ptr(name.view_bytes()),
			null,
			bytes_ptr(salt),
			to_csize(salt.length()),
			bytes_ptr(secret),
			to_csize(secret.length()),
			prk_raw,
			to_csize(EVP_MAX_MD_SIZE),
			pointer_to(prk_len),
		) != null
	}
	free(zero_raw)

	if not prk_ok {
		OPENSSL_cleanse(prk_raw, to_csize(EVP_MAX_MD_SIZE))
		free(prk_raw)
		free(block_raw)
		return error(crypto_failed())
	}

	block_u8 Ptr[UInt8] := block_raw
	var prev_block = Bytes([])
	var out = BytesBuilder()
	var made UInt = 0
	var counter = 1
	var expand_ok = true

	while expand_ok and made < length {
		var msg = BytesBuilder()
		if not prev_block.is_empty() {
			msg.append_bytes(prev_block)
		}
		if not info.is_empty() { msg.append_bytes(info) }
		msg.append(counter.to_uint8() or 0)
		counter += 1

		msg_bytes := msg.build()
		var n CSize = 0
		expand_ok = (
			EVP_Q_mac(
				null,
				bytes_ptr("HMAC\u{0000}".view_bytes()),
				null,
				bytes_ptr(name.view_bytes()),
				null,
				prk_raw.as_const(),
				prk_len,
				bytes_ptr(msg_bytes),
				to_csize(msg_bytes.length()),
				block_raw,
				to_csize(EVP_MAX_MD_SIZE),
				pointer_to(n),
			) != null
		)

		n_int UInt := n.to_int() or 0
		prev_block = msrt_bytes_from_ptr(block_u8.as_const(), n_int)

		rem UInt := length - made
		take UInt := if rem < n_int { rem } else { n_int }

		if take > 0 {
			out.append_bytes(prev_block.view(0, take))
			made += take
		}
	}

	OPENSSL_cleanse(prk_raw, to_csize(EVP_MAX_MD_SIZE))
	OPENSSL_cleanse(block_raw, to_csize(EVP_MAX_MD_SIZE))
	free(prk_raw)
	free(block_raw)
	if not expand_ok { return error(crypto_failed()) }

	return ok(out.build())
}

export fn crypto_constant_time_equal(left, right Bytes) Bool {
	len := left.length()
	if len != right.length() { return false }
	if len == 0 { return true }

	return CRYPTO_memcmp(bytes_ptr(left), bytes_ptr(right), to_csize(len)) == 0
}

export type CryptoHasher {
	md_init, md_cur Ptr[EvpMdCtx]?
	mac_init, mac_cur Ptr[EvpMacCtx]?
}

fn move CryptoHasher.close() Void! {
	md_cur := self.md_cur
	self.md_cur = null
	if md_cur != null { EVP_MD_CTX_free(md_cur) }

	md_init := self.md_init
	self.md_init = null
	if md_init != null { EVP_MD_CTX_free(md_init) }

	mac_cur := self.mac_cur
	self.mac_cur = null
	if mac_cur != null { EVP_MAC_CTX_free(mac_cur) }

	mac_init := self.mac_init
	self.mac_init = null
	if mac_init != null { EVP_MAC_CTX_free(mac_init) }
}

fn var CryptoHasher.update(data Bytes) Void {
	if data.is_empty() { return }

	md_cur := self.md_cur

	if md_cur != null {
		void EVP_DigestUpdate(md_cur, bytes_ptr(data), to_csize(data.length()))
		return
	}

	mac_cur := self.mac_cur
	if mac_cur != null {
		void EVP_MAC_update(mac_cur, bytes_ptr(data), to_csize(data.length()))
	}
}

fn var CryptoHasher.finish() Bytes {
	buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	if buf == null { return Bytes([]) }

	var n UInt = 0
	md_cur := self.md_cur
	md_init := self.md_init

	if md_cur != null and md_init != null {
		var len UInt32 = 0
		void EVP_DigestFinal_ex(md_cur, buf, pointer_to(len))
		n = len.to_int()
		void EVP_MD_CTX_copy_ex(md_cur, md_init)
	} else {
		mac_cur := self.mac_cur
		mac_init := self.mac_init

		if mac_cur != null and mac_init != null {
			var out_len CSize = 0
			void EVP_MAC_final(
				mac_cur,
				buf,
				pointer_to(out_len),
				to_csize(EVP_MAX_MD_SIZE),
			)
			n = out_len.to_int() or 0
			self.mac_cur = null
			EVP_MAC_CTX_free(mac_cur)
			self.mac_cur = EVP_MAC_CTX_dup(mac_init)
		}
	}

	u8 Ptr[UInt8] := buf
	out := msrt_bytes_from_ptr(u8.as_const(), n)
	free(buf)
	return out
}

export fn crypto_hasher_new(alg HashAlgorithm) CryptoHasher {
	md := md_of(alg_index(alg))
	md_init := EVP_MD_CTX_new()
	md_cur := EVP_MD_CTX_new()

	if (
		md == null
		or md_init == null
		or md_cur == null
		or EVP_DigestInit_ex(md_init, md, null) == 0
		or EVP_MD_CTX_copy_ex(md_cur, md_init) == 0
	) {
		EVP_MD_CTX_free(md_cur)
		EVP_MD_CTX_free(md_init)
		return CryptoHasher(md_init: null, md_cur: null, mac_init: null, mac_cur: null)
	}

	return CryptoHasher(md_init: md_init, md_cur: md_cur, mac_init: null, mac_cur: null)
}

export fn crypto_hmac_hasher_new(alg HashAlgorithm, key Bytes) CryptoHasher {
	name := md_name_cstr(alg_index(alg))
	mac := EVP_MAC_fetch(null, bytes_ptr("HMAC\u{0000}".view_bytes()), null)
	var mac_init_v Ptr[EvpMacCtx]? = null
	if mac != null { mac_init_v = EVP_MAC_CTX_new(mac) }
	EVP_MAC_free(mac)

	mac_init := mac_init_v

	if name == null or mac_init == null {
		EVP_MAC_CTX_free(mac_init)
		return CryptoHasher(md_init: null, md_cur: null, mac_init: null, mac_cur: null)
	}

	bld := OSSL_PARAM_BLD_new()
	var params_v Ptr[OsslParam]? = null
	if (
		bld != null
		and OSSL_PARAM_BLD_push_utf8_string(
			bld,
			bytes_ptr("digest\u{0000}".view_bytes()),
			bytes_ptr(name.view_bytes()),
			0,
		) != 0
	) {
		params_v = OSSL_PARAM_BLD_to_param(bld)
	}
	OSSL_PARAM_BLD_free(bld)

	params := params_v
	started := (
		params != null
		and EVP_MAC_init(
			mac_init,
			bytes_ptr(key),
			to_csize(key.length()),
			params,
		) != 0
	)
	OSSL_PARAM_free(params)

	if not started {
		EVP_MAC_CTX_free(mac_init)
		return CryptoHasher(md_init: null, md_cur: null, mac_init: null, mac_cur: null)
	}

	mac_cur := EVP_MAC_CTX_dup(mac_init)

	if mac_cur == null {
		EVP_MAC_CTX_free(mac_init)
		return CryptoHasher(md_init: null, md_cur: null, mac_init: null, mac_cur: null)
	}

	return CryptoHasher(
		md_init: null,
		md_cur: null,
		mac_init: mac_init,
		mac_cur: mac_cur,
	)
}

// ---- AES ----

fn aes_key_ok(key Bytes) Bool {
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

export fn crypto_seal(key, nonce, data, aad Bytes) Bytes! {
	data_len := data.length()
	if (not aes_key_ok(key) or nonce.length() != 12 or data_len > 68719476704) {
		return error(crypto_invalid_input())
	}

	alloc_len := if data_len > 0 { data_len } else { 1 }
	cipher := aes_gcm_cipher(key.length())
	ctx := EVP_CIPHER_CTX_new()
	buf := malloc(to_csize(alloc_len))
	tail_buf := malloc(to_csize(16))

	if cipher == null or ctx == null or buf == null or tail_buf == null {
		EVP_CIPHER_CTX_free(ctx)
		if buf != null { free(buf) }
		if tail_buf != null { free(tail_buf) }
		return error(crypto_invalid_input())
	}

	u8 Ptr[UInt8] := buf
	tail_u8 Ptr[UInt8] := tail_buf
	var n CInt = 0
	var is_ok = (
		EVP_EncryptInit_ex(
			ctx,
			cipher,
			null,
			bytes_ptr(key),
			bytes_ptr(nonce),
		) != 0
	)
	if is_ok and not aad.is_empty() {
		is_ok = (
			EVP_EncryptUpdate(
				ctx,
				null,
				pointer_to(n),
				bytes_ptr(aad),
				to_cint(aad.length()),
			) != 0
		)
	}
	if is_ok and data_len > 0 {
		is_ok = (
			EVP_EncryptUpdate(
				ctx,
				buf,
				pointer_to(n),
				bytes_ptr(data),
				to_cint(data_len),
			) != 0
		)
	}
	if is_ok {
		is_ok = EVP_EncryptFinal_ex(ctx, tail_buf, pointer_to(n)) != 0
	}
	if is_ok {
		is_ok = (
			EVP_CIPHER_CTX_ctrl(
				ctx,
				to_cint(EVP_CTRL_AEAD_GET_TAG),
				16,
				tail_buf,
			) != 0
		)
	}
	EVP_CIPHER_CTX_free(ctx)

	if not is_ok {
		free(buf)
		free(tail_buf)
		return error(crypto_invalid_input())
	}

	var out = BytesBuilder()
	if data_len > 0 {
		out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), data_len))
	}
	out.append_bytes(msrt_bytes_from_ptr(tail_u8.as_const(), 16))
	free(buf)
	free(tail_buf)
	return ok(out.build())
}

export fn crypto_open(key, nonce, data, aad Bytes) Bytes! {
	if not aes_key_ok(key) or nonce.length() != 12 {
		return error(crypto_invalid_input())
	}
	if data.length() < 16 { return error(crypto_auth_failed()) }

	len := data.length() - 16
	alloc_len := if len > 0 { len } else { 1 }
	cipher := aes_gcm_cipher(key.length())
	ctx := EVP_CIPHER_CTX_new()
	buf := malloc(to_csize(alloc_len))
	tag_buf := calloc(to_csize(16), to_csize(1))

	if cipher == null or ctx == null or buf == null or tag_buf == null {
		EVP_CIPHER_CTX_free(ctx)
		if buf != null { free(buf) }
		if tag_buf != null { free(tag_buf) }
		return error(crypto_auth_failed())
	}

	void memcpy(tag_buf, bytes_ptr(data.view(len, len + 16)), 16)

	u8 Ptr[UInt8] := buf
	var n CInt = 0
	var is_ok = (
		EVP_DecryptInit_ex(
			ctx,
			cipher,
			null,
			bytes_ptr(key),
			bytes_ptr(nonce),
		) != 0
	)
	if is_ok and not aad.is_empty() {
		is_ok = (
			EVP_DecryptUpdate(
				ctx,
				null,
				pointer_to(n),
				bytes_ptr(aad),
				to_cint(aad.length()),
			) != 0
		)
	}
	if is_ok and len > 0 {
		is_ok = (
			EVP_DecryptUpdate(
				ctx,
				buf,
				pointer_to(n),
				bytes_ptr(data),
				to_cint(len),
			) != 0
		)
	}
	if is_ok {
		is_ok = (
			EVP_CIPHER_CTX_ctrl(
				ctx,
				to_cint(EVP_CTRL_AEAD_SET_TAG),
				16,
				tag_buf,
			) != 0
		)
	}

	if is_ok {
		final_ret := EVP_DecryptFinal_ex(ctx, tag_buf, pointer_to(n))
		is_ok = final_ret > 0
	}

	EVP_CIPHER_CTX_free(ctx)
	free(tag_buf)

	if not is_ok {
		OPENSSL_cleanse(buf, to_csize(alloc_len))
		free(buf)
		return error(crypto_auth_failed())
	}

	if len == 0 {
		free(buf)
		return ok(Bytes([]))
	}

	out := msrt_bytes_from_ptr(u8.as_const(), len)
	OPENSSL_cleanse(buf, to_csize(alloc_len))
	free(buf)
	return ok(out)
}

export fn crypto_aes_ctr(key, iv, data Bytes) Bytes! {
	if not aes_key_ok(key) or iv.length() != 16 { return error(crypto_invalid_input()) }
	if data.is_empty() { return ok(Bytes([])) }

	data_len := data.length()
	chunk_cap UInt := if data_len > AES_CHUNK_MAX { AES_CHUNK_MAX } else { data_len }
	cipher := aes_ctr_cipher(key.length())
	ctx := EVP_CIPHER_CTX_new()
	buf := malloc(to_csize(chunk_cap))

	if cipher == null or ctx == null or buf == null {
		EVP_CIPHER_CTX_free(ctx)
		if buf != null { free(buf) }
		return error(crypto_failed())
	}

	u8 Ptr[UInt8] := buf
	var n CInt = 0
	var is_ok = (
		EVP_EncryptInit_ex(
			ctx,
			cipher,
			null,
			bytes_ptr(key),
			bytes_ptr(iv),
		) != 0
	)

	if data_len <= chunk_cap {
		if is_ok {
			is_ok = (
				EVP_EncryptUpdate(
					ctx,
					buf,
					pointer_to(n),
					bytes_ptr(data),
					to_cint(data_len),
				) != 0
			)
		}
		EVP_CIPHER_CTX_free(ctx)

		if not is_ok {
			free(buf)
			return error(crypto_failed())
		}

		out := msrt_bytes_from_ptr(u8.as_const(), data_len)
		free(buf)
		return ok(out)
	}

	var out = BytesBuilder()
	var at UInt = 0

	while is_ok and at < data_len {
		rem := data_len - at
		take UInt := if rem > AES_CHUNK_MAX { AES_CHUNK_MAX } else { rem }
		is_ok = (
			EVP_EncryptUpdate(
				ctx,
				buf,
				pointer_to(n),
				bytes_ptr(data.view(at, at + take)),
				to_cint(take),
			) != 0
		)

		got UInt := n.to_int()
		if is_ok and got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), got))
		}
		at += take
	}

	EVP_CIPHER_CTX_free(ctx)
	free(buf)
	if not is_ok { return error(crypto_failed()) }

	return ok(out.build())
}

export fn crypto_aes_cbc_encrypt(key, iv, data Bytes) Bytes! {
	if not aes_key_ok(key) or iv.length() != 16 { return error(crypto_invalid_input()) }

	data_len := data.length()
	chunk_cap := if data_len > AES_CHUNK_MAX { AES_CHUNK_MAX } else { if data_len > 0 { data_len } else { 16 } }
	cipher := aes_cbc_cipher(key.length())
	ctx := EVP_CIPHER_CTX_new()
	buf := malloc(to_csize(chunk_cap + 16))

	if cipher == null or ctx == null or buf == null {
		EVP_CIPHER_CTX_free(ctx)
		if buf != null { free(buf) }
		return error(crypto_failed())
	}

	u8 Ptr[UInt8] := buf
	var n CInt = 0
	var out = BytesBuilder()
	var is_ok = (
		EVP_EncryptInit_ex(
			ctx,
			cipher,
			null,
			bytes_ptr(key),
			bytes_ptr(iv),
		) != 0
	)
	var at UInt = 0

	while is_ok and at < data_len {
		rem := data_len - at
		take UInt := if rem > AES_CHUNK_MAX { AES_CHUNK_MAX } else { rem }
		ret := EVP_EncryptUpdate(
			ctx,
			buf,
			pointer_to(n),
			bytes_ptr(data.view(at, at + take)),
			to_cint(take),
		)
		is_ok = ret != 0

		got UInt := n.to_int()
		if is_ok and got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), got))
		}
		at += take
	}

	if is_ok {
		is_ok = EVP_EncryptFinal_ex(ctx, buf, pointer_to(n)) != 0

		got UInt := n.to_int()
		if is_ok and got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), got))
		}
	}

	EVP_CIPHER_CTX_free(ctx)
	free(buf)
	if not is_ok { return error(crypto_failed()) }

	return ok(out.build())
}

export fn crypto_aes_cbc_decrypt(key, iv, data Bytes) Bytes! {
	data_len := data.length()
	if (not aes_key_ok(key) or iv.length() != 16 or data_len == 0 or data_len % 16 != 0) {
		return error(crypto_invalid_input())
	}

	cipher := aes_cbc_cipher(key.length())
	ctx := EVP_CIPHER_CTX_new()
	chunk_cap := if data_len > AES_CHUNK_MAX { AES_CHUNK_MAX } else { data_len }
	buf := malloc(to_csize(chunk_cap))

	if cipher == null or ctx == null or buf == null {
		EVP_CIPHER_CTX_free(ctx)
		if buf != null { free(buf) }
		return error(crypto_failed())
	}

	u8 Ptr[UInt8] := buf
	var n CInt = 0
	var out = BytesBuilder()
	var is_ok = (
		EVP_DecryptInit_ex(
			ctx,
			cipher,
			null,
			bytes_ptr(key),
			bytes_ptr(iv),
		) != 0
	)
	if is_ok {
		void EVP_CIPHER_CTX_set_padding(ctx, 0)
	}

	var at UInt = 0

	while is_ok and at < data_len {
		rem := data_len - at
		take UInt := if rem > AES_CHUNK_MAX { AES_CHUNK_MAX } else { rem }
		ret := EVP_DecryptUpdate(
			ctx,
			buf,
			pointer_to(n),
			bytes_ptr(data.view(at, at + take)),
			to_cint(take),
		)
		is_ok = ret != 0

		got UInt := n.to_int()
		if is_ok and got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), got))
		}
		at += take
	}

	if is_ok {
		is_ok = EVP_DecryptFinal_ex(ctx, buf, pointer_to(n)) != 0

		got UInt := n.to_int()
		if is_ok and got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), got))
		}
	}

	EVP_CIPHER_CTX_free(ctx)
	OPENSSL_cleanse(buf, to_csize(chunk_cap))
	free(buf)
	if not is_ok { return error(crypto_failed()) }

	plain := out.build()
	if plain.length() != data_len { return error(crypto_auth_failed()) }

	pad UInt := plain.get(data_len - 1).to_int()
	var good = pad != 0 and pad <= 16 and pad <= data_len
	var i UInt = 0

	while good and i < pad {
		if plain.get(data_len - 1 - i).to_int() != pad { good = false }
		i += 1
	}

	if not good { return error(crypto_auth_failed()) }

	len := data_len - pad
	if len == 0 { return ok(Bytes([])) }
	if sliced := plain.slice(
		0,
		len,
	) { return ok(sliced) }

	return error(crypto_auth_failed())
}

// ---- Ed25519 ----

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

	u8 Ptr[UInt8] := sig_buf
	out := msrt_bytes_from_ptr(u8.as_const(), n.to_int() or 0)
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

	u8 Ptr[UInt8] := pub_buf
	out := msrt_bytes_from_ptr(u8.as_const(), n.to_int() or 0)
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
