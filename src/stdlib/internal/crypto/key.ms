// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr, scratch from "@std/internal/c/bytes.ms",
	count_of, to_cint, to_csize from "@std/internal/c/int.ms",
	bytes_match_25519_pkcs8,
	bytes_match_25519_spki,
	ec_scalar_tlv,
	first_element from "@std/internal/crypto/asn1.ms",
	crypto_d2i_pkcs8, crypto_d2i_pubkey from "@std/internal/crypto/der.ms",
	Engine, EvpPkey, OsslLibCtx, Pkcs8PrivKeyInfo from "@std/internal/crypto/ossl.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	BnCtx from "@std/internal/runtime/math.ms",
)

extern type EvpPkeyCtx

extern type EcGroup

extern type EcPoint

extern type Bignum

extern type OsslParamBld

extern type OsslParam

extern type Asn1Object

extern type X509Algor

extern fn malloc(size CSize) Ptr[UInt8]?

extern fn free(ptr Ptr[UInt8]) Void

extern fn memcpy(dst Ptr[UInt8], src ConstPtr[UInt8], n CSize) Ptr[UInt8]?

extern fn memcmp(a, b ConstPtr[UInt8], n CSize) CInt

extern fn OPENSSL_cleanse(ptr Ptr[UInt8], len CSize) Void

extern fn CRYPTO_free(ptr Ptr[UInt8]?, file ConstPtr[UInt8]?, line CInt) Void

extern fn CRYPTO_clear_free(
	ptr Ptr[UInt8]?, num CSize, file ConstPtr[UInt8]?, line CInt
) Void

extern fn EVP_PKEY_new_raw_private_key(
	key_type CInt, impl Ptr[Engine]?, priv ConstPtr[UInt8], len CSize
) Ptr[EvpPkey]?

extern fn EVP_PKEY_new_raw_public_key(
	key_type CInt, impl Ptr[Engine]?, point_ptr ConstPtr[UInt8], len CSize
) Ptr[EvpPkey]?

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn EVP_PKEY_get_base_id(pkey Ptr[EvpPkey]) CInt

extern fn EVP_PKEY_get_group_name(
	pkey Ptr[EvpPkey], name Ptr[UInt8], name_sz CSize, gname_len Ptr[CSize]?
) CInt

extern fn EVP_PKEY_CTX_new(pkey Ptr[EvpPkey], impl Ptr[Engine]?) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_new_from_name(
	libctx Ptr[OsslLibCtx]?, name ConstPtr[UInt8], propq ConstPtr[UInt8]?
) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_free(ctx Ptr[EvpPkeyCtx]?) Void

extern fn EVP_PKEY_fromdata_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_fromdata(
	ctx Ptr[EvpPkeyCtx], ppkey Ptr[Ptr[EvpPkey]?], selection CInt, params Ptr[OsslParam]
) CInt

extern fn EVP_PKEY_check(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_public_check(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_private_check(ctx Ptr[EvpPkeyCtx]) CInt

extern fn OSSL_PARAM_BLD_new() Ptr[OsslParamBld]?

extern fn OSSL_PARAM_BLD_push_utf8_string(
	bld Ptr[OsslParamBld], key, buf ConstPtr[UInt8], bsize CSize
) CInt

extern fn OSSL_PARAM_BLD_push_BN(
	bld Ptr[OsslParamBld], key ConstPtr[UInt8], bn ConstPtr[Bignum]
) CInt

extern fn OSSL_PARAM_BLD_push_octet_string(
	bld Ptr[OsslParamBld], key, buf ConstPtr[UInt8], bsize CSize
) CInt

extern fn OSSL_PARAM_BLD_to_param(bld Ptr[OsslParamBld]) Ptr[OsslParam]?

extern fn OSSL_PARAM_BLD_free(bld Ptr[OsslParamBld]?) Void

extern fn OSSL_PARAM_free(params Ptr[OsslParam]?) Void

extern fn EC_GROUP_new_by_curve_name(nid CInt) Ptr[EcGroup]?

extern fn EC_GROUP_free(group Ptr[EcGroup]?) Void

extern fn EC_POINT_new(group Ptr[EcGroup]) Ptr[EcPoint]?

extern fn EC_POINT_free(point Ptr[EcPoint]?) Void

extern fn EC_POINT_mul(
	group Ptr[EcGroup], r Ptr[EcPoint], n ConstPtr[Bignum], q Ptr[EcPoint]?,
	m Ptr[Bignum]?, ctx Ptr[BnCtx]?
) CInt

extern fn EC_POINT_point2oct(
	group Ptr[EcGroup], p Ptr[EcPoint], form CInt, buf Ptr[UInt8], len CSize,
	ctx Ptr[BnCtx]?
) CSize

extern fn BN_bin2bn(s ConstPtr[UInt8], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

extern fn BN_clear_free(a Ptr[Bignum]?) Void

extern fn i2d_PKCS8_PRIV_KEY_INFO(a Ptr[Pkcs8PrivKeyInfo], pp Ptr[Ptr[UInt8]?]) CInt

extern fn PKCS8_PRIV_KEY_INFO_free(a Ptr[Pkcs8PrivKeyInfo]?) Void

extern fn EVP_PKEY2PKCS8(pkey Ptr[EvpPkey]) Ptr[Pkcs8PrivKeyInfo]?

extern fn EVP_PKCS82PKEY(p8 Ptr[Pkcs8PrivKeyInfo]) Ptr[EvpPkey]?

extern fn PKCS8_pkey_get0(
	ppkoid Ptr[ConstPtr[Asn1Object]?], pk Ptr[ConstPtr[UInt8]?], ppklen Ptr[CInt],
	pa Ptr[ConstPtr[X509Algor]?], p8 Ptr[Pkcs8PrivKeyInfo]
) CInt

extern fn X509_ALGOR_get0(
	paobj Ptr[ConstPtr[Asn1Object]?],
	pptype Ptr[CInt],
	// ms: allow MSL143 an ASN.1 value of the type its tag names; the caller types it
	ppval Ptr[ConstPtr[Void]?],
	algor ConstPtr[X509Algor]
) Void

extern fn OBJ_obj2nid(o ConstPtr[Asn1Object]?) CInt

extern fn i2d_PUBKEY(a Ptr[EvpPkey], pp Ptr[Ptr[UInt8]?]) CInt

export K_NONE := 0
export K_P256 := 1
export K_P384 := 2
export K_P521 := 3
export K_X25519 := 4
export K_ED25519 := 5
export K_RSA := 6
EVP_PKEY_RSA := 6
EVP_PKEY_EC := 408
EVP_PKEY_X25519 := 1034
EVP_PKEY_ED25519 := 1087
EVP_PKEY_KEYPAIR := 135
NID_UNDEF := 0
NID_P256 := 415
NID_P384 := 715
NID_P521 := 716
POINT_CONVERSION_UNCOMPRESSED := 4
V_ASN1_OBJECT := 6
EC_POINT_MAX UInt := 133

// A parsed key and its kind (one of the K_ constants); the key is null when `kind` is
// K_NONE.
export type ParsedKey {
	kind Int
	key Ptr[EvpPkey]?
}

// The key of a PKCS#8 private key DER (Curve25519, ECDSA or RSA), or no key when it is
// not one this module accepts.
export fn parse_private(v &Bytes) ParsedKey {
	len := first_element(v)
	if len == 0 { return no_key() }

	if len == 48 {
		raw := parse_25519_private(v)
		if raw.key != null { return raw }
	}

	return parse_pkcs8_private(v, len)
}

// The key of a canonical SubjectPublicKeyInfo DER (Curve25519, ECDSA or RSA), or no
// key.
export fn parse_public(v &Bytes) ParsedKey {
	vlen := v.length()

	if vlen == 44 {
		raw := parse_25519_public(v)
		if raw.key != null { return raw }
	}

	if vlen == 0 { return no_key() }

	return parse_spki_public(v, vlen)
}

// The PKCS#8 DER of `key`.
export fn export_pkcs8(key Ptr[EvpPkey]) Bytes! {
	info := EVP_PKEY2PKCS8(key)
	if info == null { return error(invalid_input()) }

	var der Ptr[UInt8]? = null
	n := count_of(i2d_PKCS8_PRIV_KEY_INFO(info, pointer_to(der)).to_int())
	PKCS8_PRIV_KEY_INFO_free(info)

	der_nn := der

	if n == 0 or der_nn == null {
		if der_nn != null { CRYPTO_clear_free(der_nn, to_csize(n), null, 0) }
		return error(invalid_input())
	}

	out := msrt_bytes_from_ptr(der_nn.as_const(), n)
	CRYPTO_clear_free(der_nn, to_csize(n), null, 0)
	return ok(out)
}

// The PKCS#8 DER of a freshly generated `key` (released here), or an error when
// `gen_ok` is false or there is no key.
export fn export_generated(key Ptr[EvpPkey]?, gen_ok Bool) Bytes! {
	if not gen_ok or key == null {
		EVP_PKEY_free(key)
		return error(invalid_input())
	}

	res := export_pkcs8(key)
	EVP_PKEY_free(key)
	return res
}

// The ASN.1 pieces of a PKCS#8 PrivateKeyInfo that key parsing reads.
type Pkcs8Parts {
	inner_len UInt
	param_type Int
	alg_oid ConstPtr[Asn1Object]?
	inner ConstPtr[UInt8]?
	// ms: allow MSL143 an ASN.1 value of the type its tag names; the caller types it
	param ConstPtr[Void]?
}

fn no_key() ParsedKey {
	return ParsedKey(key: null, kind: K_NONE)
}

fn ec_kind(key Ptr[EvpPkey]) Int {
	name := scratch(32)
	if EVP_PKEY_get_group_name(key, name.pointer(), 32, null) != 1 { return K_NONE }
	if (
		memcmp(
			name.pointer().as_const(), bytes_ptr("prime256v1\u{0000}".view_bytes()), 11
		) == 0
	) {
		return K_P256
	}
	if (
		memcmp(
			name.pointer().as_const(), bytes_ptr("secp384r1\u{0000}".view_bytes()), 10
		) == 0
	) {
		return K_P384
	}
	if (
		memcmp(
			name.pointer().as_const(), bytes_ptr("secp521r1\u{0000}".view_bytes()), 10
		) == 0
	) {
		return K_P521
	}

	return K_NONE
}

fn der_equal(enc Ptr[UInt8]?, enc_len UInt, der &Bytes, len UInt, clear Bool) Bool {
	enc_nn := enc
	if enc_nn == null { return false }

	same := (
		enc_len == len
		and (len == 0 or memcmp(enc_nn.as_const(), bytes_ptr(der), to_csize(len)) == 0)
	)

	if clear and enc_len > 0 {
		CRYPTO_clear_free(enc_nn, to_csize(enc_len), null, 0)
	} else {
		CRYPTO_free(enc_nn, null, 0)
	}

	return same
}

fn curve_name_cstr(curve Int) String? {
	if curve == NID_P256 { return "P-256\u{0000}" }
	if curve == NID_P384 { return "P-384\u{0000}" }
	if curve == NID_P521 { return "P-521\u{0000}" }

	return null
}

fn curve_kind(curve Int) Int {
	if curve == NID_P256 { return K_P256 }
	if curve == NID_P384 { return K_P384 }
	if curve == NID_P521 { return K_P521 }

	return K_NONE
}

// Writes the uncompressed encoding of the point d * G on `group` to `buf` (EC_POINT_MAX
// bytes): its length, or 0.
fn ec_point_encode(group Ptr[EcGroup], d ConstPtr[Bignum], buf Ptr[UInt8]) UInt {
	point := EC_POINT_new(group)
	if point == null { return 0 }

	var len CSize = 0
	if EC_POINT_mul(group, point, d, null, null, null) == 1 {
		len = EC_POINT_point2oct(
			group, point, to_cint(POINT_CONVERSION_UNCOMPRESSED), buf,
			to_csize(EC_POINT_MAX), null
		)
	}
	EC_POINT_free(point)
	return len
}

// Writes the public point of the scalar `d` on the curve `curve` to `buf`: its length,
// or 0.
fn ec_public_point(d ConstPtr[Bignum], curve Int, buf Ptr[UInt8]) UInt {
	group := EC_GROUP_new_by_curve_name(to_cint(curve))
	if group == null { return 0 }

	len := ec_point_encode(group, d, buf)
	EC_GROUP_free(group)
	return len
}

// The key of the keypair `d` and its public point (`point_len` bytes at `point_ptr`) on
// the named group. The parameters refer to their key names until the key is built, so
// the builder and `fromdata` share this frame.
fn ec_key_from_params(
	d ConstPtr[Bignum], name_cstr &String, point_ptr ConstPtr[UInt8], point_len UInt
) Ptr[EvpPkey]? {
	bld := OSSL_PARAM_BLD_new()
	if bld == null { return null }

	var params Ptr[OsslParam]? = null
	if (
		OSSL_PARAM_BLD_push_utf8_string(
			bld, bytes_ptr("group\u{0000}".view_bytes()),
			bytes_ptr(name_cstr.view_bytes()), 0
		) != 0
		and OSSL_PARAM_BLD_push_BN(
			bld, bytes_ptr("priv\u{0000}".view_bytes()), d
		) != 0
		and OSSL_PARAM_BLD_push_octet_string(
			bld, bytes_ptr("pub\u{0000}".view_bytes()), point_ptr, to_csize(point_len)
		) != 0
	) {
		params = OSSL_PARAM_BLD_to_param(bld)
	}
	OSSL_PARAM_BLD_free(bld)

	p_nn := params
	if p_nn == null { return null }

	key := ec_key_fromdata(p_nn)
	OSSL_PARAM_free(p_nn)
	return key
}

fn ec_key_fromdata(params Ptr[OsslParam]) Ptr[EvpPkey]? {
	ctx := EVP_PKEY_CTX_new_from_name(null, bytes_ptr("EC\u{0000}".view_bytes()), null)
	if ctx == null { return null }

	var key Ptr[EvpPkey]? = null

	if (
		EVP_PKEY_fromdata_init(ctx) != 1
		or EVP_PKEY_fromdata(
			ctx, pointer_to(key), to_cint(EVP_PKEY_KEYPAIR), params
		) != 1
	) {
		EVP_PKEY_free(key)
		key = null
	}

	EVP_PKEY_CTX_free(ctx)
	return key
}

// The key pair of the scalar `d`, with its public point computed into `buf`
// (EC_POINT_MAX bytes).
fn ec_pair_with_point(
	d ConstPtr[Bignum], curve Int, name_cstr &String, buf Ptr[UInt8]
) Ptr[EvpPkey]? {
	point_len := ec_public_point(d, curve, buf)
	if point_len == 0 { return null }

	return ec_key_from_params(d, name_cstr, buf.as_const(), point_len)
}

fn ec_pair_from_scalar(d ConstPtr[Bignum], curve Int, name_cstr &String) Ptr[EvpPkey]? {
	buf := malloc(to_csize(EC_POINT_MAX))
	if buf == null { return null }

	key := ec_pair_with_point(d, curve, name_cstr, buf)
	free(buf)
	return key
}

fn ec_private_scalar(inner ConstPtr[UInt8], inner_len UInt) Ptr[Bignum]? {
	if inner_len == 0 { return null }

	ibytes := msrt_bytes_from_ptr(inner, inner_len)
	scalar := ec_scalar_tlv(ibytes, inner_len)
	if not scalar.ok { return null }

	return BN_bin2bn(
		bytes_ptr(
			ibytes.view(
				scalar.content_start, scalar.content_start + scalar.content_len
			)
		),
		to_cint(scalar.content_len.to_int() or 0),
		null,
	)
}

fn parse_ec_private(inner ConstPtr[UInt8], inner_len UInt, curve Int) ParsedKey {
	name_cstr := curve_name_cstr(curve)
	if name_cstr == null { return no_key() }

	scalar := ec_private_scalar(inner, inner_len)
	if scalar == null { return no_key() }

	k0 := ec_pair_from_scalar(scalar.as_const(), curve, name_cstr)
	BN_clear_free(scalar)
	if k0 == null { return no_key() }

	check := EVP_PKEY_CTX_new(k0, null)
	valid := check != null and EVP_PKEY_private_check(check) == 1
	EVP_PKEY_CTX_free(check)

	if not valid {
		EVP_PKEY_free(k0)
		return no_key()
	}

	return ParsedKey(kind: curve_kind(curve), key: k0)
}

fn rsa_private_valid(key Ptr[EvpPkey], der &Bytes, len UInt) Bool {
	check := EVP_PKEY_CTX_new(key, null)
	valid := check != null and EVP_PKEY_check(check) == 1
	EVP_PKEY_CTX_free(check)
	if not valid { return false }

	again := EVP_PKEY2PKCS8(key)
	if again == null { return false }

	var enc Ptr[UInt8]? = null
	n := count_of(i2d_PKCS8_PRIV_KEY_INFO(again, pointer_to(enc)).to_int())
	PKCS8_PRIV_KEY_INFO_free(again)
	return der_equal(enc, n, der, len, true)
}

fn private_25519(v &Bytes, last_oid, key_type, kind Int) ParsedKey {
	if not bytes_match_25519_pkcs8(v, last_oid) { return no_key() }

	k := EVP_PKEY_new_raw_private_key(
		to_cint(key_type), null, bytes_ptr(v.view(16, 48)), 32
	)
	if k == null { return no_key() }

	return ParsedKey(key: k, kind: kind)
}

fn public_25519(v &Bytes, last_oid, key_type, kind Int) ParsedKey {
	if not bytes_match_25519_spki(v, last_oid) { return no_key() }

	k := EVP_PKEY_new_raw_public_key(
		to_cint(key_type), null, bytes_ptr(v.view(12, 44)), 32
	)
	if k == null { return no_key() }

	return ParsedKey(key: k, kind: kind)
}

fn parse_25519_private(v &Bytes) ParsedKey {
	x25519 := private_25519(v, 0x6e, EVP_PKEY_X25519, K_X25519)
	if x25519.key != null { return x25519 }

	return private_25519(v, 0x70, EVP_PKEY_ED25519, K_ED25519)
}

fn parse_25519_public(v &Bytes) ParsedKey {
	x25519 := public_25519(v, 0x6e, EVP_PKEY_X25519, K_X25519)
	if x25519.key != null { return x25519 }

	return public_25519(v, 0x70, EVP_PKEY_ED25519, K_ED25519)
}

// The PrivateKeyInfo of a PKCS#8 DER, or null; the DER is copied and the copy wiped.
fn pkcs8_info(v &Bytes, len UInt) Ptr[Pkcs8PrivKeyInfo]? {
	raw := malloc(to_csize(len))
	if raw == null { return null }

	void memcpy(raw, bytes_ptr(v), to_csize(len))

	u8 ConstPtr[UInt8] := raw.as_const()
	info_raw := crypto_d2i_pkcs8(u8, len.to_int() or 0)
	OPENSSL_cleanse(raw, to_csize(len))
	free(raw)
	if info_raw == null { return null }

	info Ptr[Pkcs8PrivKeyInfo] := info_raw
	return info
}

fn pkcs8_parts(info Ptr[Pkcs8PrivKeyInfo]) Pkcs8Parts? {
	var alg_oid ConstPtr[Asn1Object]? = null
	var inner ConstPtr[UInt8]? = null
	var inner_len CInt = 0
	var alg ConstPtr[X509Algor]? = null
	if (
		PKCS8_pkey_get0(
			pointer_to(alg_oid), pointer_to(inner), pointer_to(inner_len),
			pointer_to(alg), info
		) == 0
	) {
		return null
	}

	var param_type CInt = 0

	// ms: allow MSL143 an ASN.1 value of the type its tag names; the caller types it
	var param ConstPtr[Void]? = null
	alg_nn := alg
	if alg_nn != null {
		X509_ALGOR_get0(
			pointer_to(alg_oid), pointer_to(param_type), pointer_to(param), alg_nn
		)
	}
	return Pkcs8Parts(
		alg_oid: alg_oid, inner: inner, inner_len: count_of(inner_len.to_int()),
		param_type: param_type.to_int(), param: param
	)
}

fn parse_pkcs8_private(v &Bytes, len UInt) ParsedKey {
	info := pkcs8_info(v, len)
	if info == null { return no_key() }

	parts := pkcs8_parts(info)

	if parts == null {
		PKCS8_PRIV_KEY_INFO_free(info)
		return no_key()
	}

	if OBJ_obj2nid(parts.alg_oid).to_int() == EVP_PKEY_EC {
		res := parse_ec_parts(parts)
		PKCS8_PRIV_KEY_INFO_free(info)
		return res
	}

	key := EVP_PKCS82PKEY(info)
	PKCS8_PRIV_KEY_INFO_free(info)
	return rsa_parsed(key, v, len)
}

// The EC private key of the PKCS#8 parts, whose algorithm parameter names the curve.
fn parse_ec_parts(parts &Pkcs8Parts) ParsedKey {
	var curve = NID_UNDEF
	param := parts.param

	if parts.param_type == V_ASN1_OBJECT and param != null {
		oid ConstPtr[Asn1Object] := param
		curve = OBJ_obj2nid(oid).to_int()
	}

	inner := parts.inner
	if inner == null { return no_key() }

	return parse_ec_private(inner, parts.inner_len, curve)
}

fn rsa_parsed(key Ptr[EvpPkey]?, v &Bytes, len UInt) ParsedKey {
	if key == null { return no_key() }
	if (
		EVP_PKEY_get_base_id(key).to_int() == EVP_PKEY_RSA
		and rsa_private_valid(key, v, len)
	) {
		return ParsedKey(key: key, kind: K_RSA)
	}

	EVP_PKEY_free(key)
	return no_key()
}

// The key of a SubjectPublicKeyInfo DER that is already in canonical form and of a kind
// this module accepts.
fn parse_spki_public(v &Bytes, vlen UInt) ParsedKey {
	raw := malloc(to_csize(vlen))
	if raw == null { return no_key() }

	void memcpy(raw, bytes_ptr(v), to_csize(vlen))

	u8 ConstPtr[UInt8] := raw.as_const()
	key_raw := crypto_d2i_pubkey(u8, vlen.to_int() or 0)
	free(raw)
	if key_raw == null { return no_key() }

	key Ptr[EvpPkey] := key_raw
	var enc Ptr[UInt8]? = null
	n := count_of(i2d_PUBKEY(key, pointer_to(enc)).to_int())
	kind := spki_kind(key, der_equal(enc, n, v, vlen, false))

	if kind == K_NONE {
		EVP_PKEY_free(key)
		return no_key()
	}

	return ParsedKey(key: key, kind: kind)
}

fn spki_kind(key Ptr[EvpPkey], canonical Bool) Int {
	if not canonical { return K_NONE }

	id := EVP_PKEY_get_base_id(key).to_int()
	if id == EVP_PKEY_EC { return ec_kind(key) }
	if id == EVP_PKEY_RSA { return K_RSA }

	return K_NONE
}
