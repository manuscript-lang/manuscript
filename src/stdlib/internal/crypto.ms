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

extern type OsslParamBld

extern type OsslParam

extern fn malloc(size CSize) Ptr[Void]?

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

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

EVP_MAX_MD_SIZE := 64

export fn to_csize(n Int) CSize {
	return (if n > 0 { n } else { 0 }).to_uint64() or 0
}

export fn to_cint(n Int) CInt {
	return n.to_int32() or 0
}

// The first `n` bytes at `ptr`, copied.
export fn crypto_bytes_from(ptr Ptr[Void], n Int) Bytes {
	u8 Ptr[UInt8] := ptr
	return msrt_bytes_from_ptr(u8.as_const(), n)
}

// Frees `ptr` when it is not null.
export fn free_opt(ptr Ptr[Void]?) Void {
	if ptr != null { free(ptr) }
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
	if index >= 6 { return md_sha3(index) }

	match index {
		0 => return EVP_md5()
		1 => return EVP_sha1()
		2 => return EVP_sha224()
		3 => return EVP_sha256()
		4 => return EVP_sha384()
		5 => return EVP_sha512()
		_ => return null
	}
}

fn md_sha3(index Int) Ptr[EvpMd]? {
	match index {
		6 => return EVP_sha3_256()
		7 => return EVP_sha3_384()
		8 => return EVP_sha3_512()
		_ => return null
	}
}

fn md_name_cstr(index Int) String? {
	if index >= 6 { return md_sha3_name(index) }

	match index {
		0 => return "MD5\u{0000}"
		1 => return "SHA1\u{0000}"
		2 => return "SHA224\u{0000}"
		3 => return "SHA256\u{0000}"
		4 => return "SHA384\u{0000}"
		5 => return "SHA512\u{0000}"
		_ => return null
	}
}

fn md_sha3_name(index Int) String? {
	match index {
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

	n := hmac_raw(name, key, data, buf)

	if n == null {
		free(buf)
		return error(crypto_failed())
	}

	out := crypto_bytes_from(buf, n.to_int() or 0)
	free(buf)
	return ok(out)
}

export fn crypto_derive_key(
	alg HashAlgorithm,
	password,
	salt Bytes,
	iterations,
	length Int,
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

export fn crypto_hkdf(alg HashAlgorithm, secret, salt, info Bytes, length Int) Bytes! {
	idx := alg_index(alg)
	md := md_of(idx)
	name := md_name_cstr(idx)
	if md == null or name == null { return error(crypto_unsupported()) }

	size := EVP_MD_get_size(md).to_int()
	if length <= 0 or length > 255 * size { return error(crypto_invalid_input()) }

	prk_raw := calloc(to_csize(EVP_MAX_MD_SIZE), to_csize(1))
	block_raw := calloc(to_csize(EVP_MAX_MD_SIZE), to_csize(1))

	if prk_raw == null or block_raw == null {
		free_opt(prk_raw)
		free_opt(block_raw)
		return error(crypto_failed())
	}

	prk := hkdf_extract(idx, salt, secret, size, prk_raw)

	if prk == null {
		hkdf_free(prk_raw, block_raw)
		return error(crypto_failed())
	}

	out := hkdf_expand(prk, block_raw, info, length)
	hkdf_free(prk_raw, block_raw)
	return out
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

	var n = 0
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

// The pseudo-random key of an HKDF run: the digest index of its MAC, the buffer it
// lives in, and its length.
type HkdfPrk {
	idx Int
	ptr Ptr[Void]
	len CSize
}

// HMAC of `data` under `key` into `out`, which holds EVP_MAX_MD_SIZE bytes. The MAC
// length, or null on failure.
fn hmac_raw(name String, key, data Bytes, out Ptr[Void]) CSize? {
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
		out,
		to_csize(EVP_MAX_MD_SIZE),
		pointer_to(n),
	)
	if ok_ptr == null { return null }

	return n
}

// HMAC of `data` under the key held in `prk`, into `out` as `hmac_raw` does.
fn hmac_prk(prk HkdfPrk, data Bytes, out Ptr[Void]) CSize? {
	name := md_name_cstr(prk.idx)
	if name == null { return null }

	var n CSize = 0
	ok_ptr := EVP_Q_mac(
		null,
		bytes_ptr("HMAC\u{0000}".view_bytes()),
		null,
		bytes_ptr(name.view_bytes()),
		null,
		prk.ptr.as_const(),
		prk.len,
		bytes_ptr(data),
		to_csize(data.length()),
		out,
		to_csize(EVP_MAX_MD_SIZE),
		pointer_to(n),
	)
	if ok_ptr == null { return null }

	return n
}

fn zero_bytes(count Int) Bytes {
	var zeros = BytesBuilder()
	var i = 0

	while i < count {
		zeros.append(0)
		i += 1
	}

	return zeros.build()
}

// HKDF-Extract: the pseudo-random key from `secret` under `salt` (or `size` zero bytes)
// into `prk_raw`.
fn hkdf_extract(idx Int, salt, secret Bytes, size Int, prk_raw Ptr[Void]) HkdfPrk? {
	name := md_name_cstr(idx)
	if name == null { return null }

	len := if salt.is_empty() {
		hmac_raw(name, zero_bytes(size), secret, prk_raw)
	} else {
		hmac_raw(name, salt, secret, prk_raw)
	}
	if len == null { return null }

	return HkdfPrk(idx: idx, ptr: prk_raw, len: len)
}

// One HKDF-Expand block, T(counter) = HMAC(prk, T(counter - 1) | info | counter), into
// `block`. Its length, or null.
fn hkdf_block(prk HkdfPrk, block Ptr[Void], prev, info Bytes, counter Int) Int? {
	var msg = BytesBuilder()
	msg.append_bytes(prev)
	msg.append_bytes(info)
	msg.append(counter.to_uint8() or 0)

	n := hmac_prk(prk, msg.build(), block)
	if n == null { return null }

	return n.to_int() or 0
}

fn hkdf_expand(prk HkdfPrk, block Ptr[Void], info Bytes, length Int) Bytes! {
	var prev = Bytes([])
	var out = BytesBuilder()
	var made = 0
	var counter = 1

	while made < length {
		n := hkdf_block(prk, block, prev, info, counter)
		if n == null { return error(crypto_failed()) }

		counter += 1
		prev = crypto_bytes_from(block, n)

		take := if length - made < n { length - made } else { n }

		if take > 0 {
			out.append_bytes(prev.view(0, take))
			made += take
		}
	}

	return ok(out.build())
}

fn hkdf_free(prk_raw, block_raw Ptr[Void]) Void {
	OPENSSL_cleanse(prk_raw, to_csize(EVP_MAX_MD_SIZE))
	OPENSSL_cleanse(block_raw, to_csize(EVP_MAX_MD_SIZE))
	free(prk_raw)
	free(block_raw)
}
