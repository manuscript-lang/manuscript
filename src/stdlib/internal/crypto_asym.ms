// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	Curve, HashAlgorithm from "@std/crypto/crypto.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	EvpMd,
	alg_index,
	crypto_auth_failed,
	crypto_invalid_input,
	crypto_unsupported,
	curve_index,
	md_of from "@std/internal/crypto.ms",
	crypto_d2i_pkcs8, crypto_d2i_pubkey from "@std/internal/crypto_der.ms",
)

extern type EvpPkey

extern type EvpPkeyCtx

extern type EcGroup

extern type EcPoint

extern type Bignum

extern type OsslParamBld

extern type OsslParam

extern type Pkcs8PrivKeyInfo

extern type Asn1Object

extern type X509Algor

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn memcmp(a, b ConstPtr[Void], n CSize) CInt

extern fn OPENSSL_cleanse(ptr Ptr[Void], len CSize) Void

extern fn CRYPTO_free(ptr Ptr[Void]?, file ConstPtr[Void]?, line CInt) Void

extern fn CRYPTO_clear_free(
	ptr Ptr[Void]?,
	num CSize,
	file ConstPtr[Void]?,
	line CInt,
) Void

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn EVP_Digest(
	data ConstPtr[Void],
	count CSize,
	md Ptr[Void],
	size Ptr[UInt32]?,
	digest Ptr[EvpMd],
	impl Ptr[Void]?,
) CInt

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

extern fn EVP_PKEY_get_base_id(pkey Ptr[EvpPkey]) CInt

extern fn EVP_PKEY_get_size(pkey Ptr[EvpPkey]) CInt

extern fn EVP_PKEY_get_group_name(
	pkey Ptr[EvpPkey],
	name Ptr[Void],
	name_sz CSize,
	gname_len Ptr[CSize]?,
) CInt

extern fn EVP_PKEY_CTX_new(pkey Ptr[EvpPkey], impl Ptr[Void]?) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_new_from_name(
	libctx Ptr[Void]?,
	name ConstPtr[Void],
	propq ConstPtr[Void]?,
) Ptr[EvpPkeyCtx]?

extern fn EVP_PKEY_CTX_free(ctx Ptr[EvpPkeyCtx]?) Void

extern fn EVP_PKEY_fromdata_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_fromdata(
	ctx Ptr[EvpPkeyCtx],
	ppkey Ptr[Ptr[EvpPkey]?],
	selection CInt,
	params Ptr[OsslParam],
) CInt

extern fn EVP_PKEY_keygen_init(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_generate(ctx Ptr[EvpPkeyCtx], ppkey Ptr[Ptr[EvpPkey]?]) CInt

extern fn EVP_PKEY_check(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_public_check(ctx Ptr[EvpPkeyCtx]) CInt

extern fn EVP_PKEY_private_check(ctx Ptr[EvpPkeyCtx]) CInt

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

extern fn EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx Ptr[EvpPkeyCtx], nid CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_keygen_bits(ctx Ptr[EvpPkeyCtx], bits CInt) CInt

extern fn EVP_PKEY_CTX_set_signature_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_CTX_set_rsa_padding(ctx Ptr[EvpPkeyCtx], pad CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_pss_saltlen(ctx Ptr[EvpPkeyCtx], saltlen CInt) CInt

extern fn EVP_PKEY_CTX_set_rsa_mgf1_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn EVP_PKEY_CTX_set_rsa_oaep_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

extern fn OSSL_PARAM_BLD_new() Ptr[OsslParamBld]?

extern fn OSSL_PARAM_BLD_push_utf8_string(
	bld Ptr[OsslParamBld],
	key,
	buf ConstPtr[Void],
	bsize CSize,
) CInt

extern fn OSSL_PARAM_BLD_push_BN(
	bld Ptr[OsslParamBld],
	key ConstPtr[Void],
	bn ConstPtr[Bignum],
) CInt

extern fn OSSL_PARAM_BLD_push_octet_string(
	bld Ptr[OsslParamBld],
	key,
	buf ConstPtr[Void],
	bsize CSize,
) CInt

extern fn OSSL_PARAM_BLD_to_param(bld Ptr[OsslParamBld]) Ptr[OsslParam]?

extern fn OSSL_PARAM_BLD_free(bld Ptr[OsslParamBld]?) Void

extern fn OSSL_PARAM_free(params Ptr[OsslParam]?) Void

extern fn EC_GROUP_new_by_curve_name(nid CInt) Ptr[EcGroup]?

extern fn EC_GROUP_free(group Ptr[EcGroup]?) Void

extern fn EC_POINT_new(group Ptr[EcGroup]) Ptr[EcPoint]?

extern fn EC_POINT_free(point Ptr[EcPoint]?) Void

extern fn EC_POINT_mul(
	group Ptr[EcGroup],
	r Ptr[EcPoint],
	n ConstPtr[Bignum],
	q Ptr[EcPoint]?,
	m Ptr[Bignum]?,
	ctx Ptr[Void]?,
) CInt

extern fn EC_POINT_point2oct(
	group Ptr[EcGroup],
	p Ptr[EcPoint],
	form CInt,
	buf Ptr[Void],
	len CSize,
	ctx Ptr[Void]?,
) CSize

extern fn BN_bin2bn(s ConstPtr[Void], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

extern fn BN_clear_free(a Ptr[Bignum]?) Void

extern fn i2d_PKCS8_PRIV_KEY_INFO(a Ptr[Pkcs8PrivKeyInfo], pp Ptr[Ptr[UInt8]?]) CInt

extern fn PKCS8_PRIV_KEY_INFO_free(a Ptr[Pkcs8PrivKeyInfo]?) Void

extern fn EVP_PKEY2PKCS8(pkey Ptr[EvpPkey]) Ptr[Pkcs8PrivKeyInfo]?

extern fn EVP_PKCS82PKEY(p8 Ptr[Pkcs8PrivKeyInfo]) Ptr[EvpPkey]?

extern fn PKCS8_pkey_get0(
	ppkoid Ptr[ConstPtr[Asn1Object]?],
	pk Ptr[ConstPtr[UInt8]?],
	ppklen Ptr[CInt],
	pa Ptr[ConstPtr[X509Algor]?],
	p8 Ptr[Pkcs8PrivKeyInfo],
) CInt

extern fn X509_ALGOR_get0(
	paobj Ptr[ConstPtr[Asn1Object]?],
	pptype Ptr[CInt],
	ppval Ptr[ConstPtr[Void]?],
	algor ConstPtr[X509Algor],
) Void

extern fn OBJ_obj2nid(o ConstPtr[Asn1Object]?) CInt

extern fn i2d_PUBKEY(a Ptr[EvpPkey], pp Ptr[Ptr[UInt8]?]) CInt

K_NONE := 0
K_P256 := 1
K_P384 := 2
K_P521 := 3
K_X25519 := 4
K_ED25519 := 5
K_RSA := 6
EVP_MAX_MD_SIZE := 64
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
V_ASN1_INTEGER := 2
V_ASN1_OCTET_STRING := 4
V_ASN1_OBJECT := 6
V_ASN1_SEQUENCE := 48
RSA_PKCS1_PADDING := 1
RSA_PKCS1_OAEP_PADDING := 4
RSA_PKCS1_PSS_PADDING := 6
RSA_PSS_SALTLEN_DIGEST := -1

fn to_csize(n Int) CSize {
	return (if n > 0 { n } else { 0 }).to_uint64() or 0
}

fn to_cint(n Int) CInt {
	return n.to_int32() or 0
}

// ---- curve25519 DER builders ----

fn append_pkcs8_25519_prefix(var out BytesBuilder, last_oid Int) Void {
	out.append(0x30)
	out.append(0x2e)
	out.append(0x02)
	out.append(0x01)
	out.append(0x00)
	out.append(0x30)
	out.append(0x05)
	out.append(0x06)
	out.append(0x03)
	out.append(0x2b)
	out.append(0x65)
	out.append(last_oid.to_uint8() or 0)
	out.append(0x04)
	out.append(0x22)
	out.append(0x04)
	out.append(0x20)
}

fn append_spki_25519_prefix(var out BytesBuilder, last_oid Int) Void {
	out.append(0x30)
	out.append(0x2a)
	out.append(0x30)
	out.append(0x05)
	out.append(0x06)
	out.append(0x03)
	out.append(0x2b)
	out.append(0x65)
	out.append(last_oid.to_uint8() or 0)
	out.append(0x03)
	out.append(0x21)
	out.append(0x00)
}

fn bytes_match_25519_pkcs8(der Bytes, last_oid Int) Bool {
	if der.length() < 16 { return false }

	var want = BytesBuilder()
	append_pkcs8_25519_prefix(want, last_oid)

	prefix := want.build()
	for i in 0..16 {
		if der.get(i) != prefix.get(i) { return false }
	}
	return true
}

fn bytes_match_25519_spki(der Bytes, last_oid Int) Bool {
	if der.length() < 12 { return false }

	var want = BytesBuilder()
	append_spki_25519_prefix(want, last_oid)

	prefix := want.build()
	for i in 0..12 {
		if der.get(i) != prefix.get(i) { return false }
	}
	return true
}

// ---- DER & key parsing ----

fn first_element(der Bytes) UInt {
	n := der.length()
	if n < 2 or der.get(
		0
	).to_int() != V_ASN1_SEQUENCE { return 0 }

	b1 UInt := der.get(1).to_int()
	var len UInt = 0
	var hdr UInt = 2

	if b1 < 0x80 {
		len = b1
	} else {
		k := b1 % 128
		if k < 1 or k > 4 or n < 2 + k { return 0 }

		for i in 0..k {
			len = len * 256 + der.get(2 + i).to_int()
		}
		hdr = 2 + k
	}

	if len <= n - hdr { return hdr + len }

	return 0
}

type DerTlv {
	ok Bool
	tag, content_start, content_len, next Int
}

fn read_der_tlv(bytes Bytes, start UInt, limit UInt) DerTlv {
	bad := DerTlv(ok: false, tag: 0, content_start: 0, content_len: 0, next: 0)
	if start + 2 > limit { return bad }

	tag := bytes.get(start).to_int()
	if (tag % 32) == 31 { return bad }

	b1 := bytes.get(start + 1).to_int()
	var len = 0
	var hdr UInt = 2

	if b1 < 0x80 {
		len = b1
	} else {
		k UInt := b1 % 128
		if k < 1 or k > 4 or start + 2 + k > limit { return bad }

		for i in 0..k {
			len = len * 256 + bytes.get(start + 2 + i).to_int()
		}
		hdr = 2 + k
	}

	cstart := start + hdr
	if len < 0 or len > limit - cstart { return bad }

	return DerTlv(
		ok: true,
		tag: tag,
		content_start: cstart,
		content_len: len,
		next: cstart + len,
	)
}

fn ec_kind(key Ptr[EvpPkey]) Int {
	buf := malloc(32)
	if buf == null { return K_NONE }

	if EVP_PKEY_get_group_name(key, buf, 32, null) != 1 {
		free(buf)
		return K_NONE
	}

	var kind = K_NONE

	if memcmp(buf.as_const(), bytes_ptr("prime256v1\u{0000}".view_bytes()), 11) == 0 {
		kind = K_P256
	} else if (
		memcmp(
			buf.as_const(),
			bytes_ptr("secp384r1\u{0000}".view_bytes()),
			10,
		) == 0
	) {
		kind = K_P384
	} else if (
		memcmp(
			buf.as_const(),
			bytes_ptr("secp521r1\u{0000}".view_bytes()),
			10,
		) == 0
	) {
		kind = K_P521
	}

	free(buf)
	return kind
}

fn der_equal(enc Ptr[UInt8]?, enc_len Int, der Bytes, len UInt, clear Bool) Bool {
	enc_nn := enc
	if enc_nn == null { return false }

	same := (
		enc_len >= 0
		and enc_len == len
		and (
			len == 0
			or memcmp(enc_nn.as_const(), bytes_ptr(der), to_csize(len)) == 0
		)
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

fn ec_pair_from_scalar(d ConstPtr[Bignum], curve Int, name_cstr String) Ptr[EvpPkey]? {
	bld := OSSL_PARAM_BLD_new()
	group := EC_GROUP_new_by_curve_name(to_cint(curve))
	var point Ptr[EcPoint]? = null
	if group != null { point = EC_POINT_new(group) }

	point_nn := point
	pub_buf := malloc(133)
	var pub_len CSize = 0
	if group != null and point_nn != null and pub_buf != null {
		if EC_POINT_mul(group, point_nn, d, null, null, null) == 1 {
			pub_len = EC_POINT_point2oct(
				group,
				point_nn,
				to_cint(POINT_CONVERSION_UNCOMPRESSED),
				pub_buf,
				133,
				null,
			)
		}
	}
	EC_POINT_free(point_nn)
	EC_GROUP_free(group)

	var params Ptr[OsslParam]? = null
	if (
		bld != null
		and pub_buf != null
		and (pub_len.to_int() or 0) > 0
		and OSSL_PARAM_BLD_push_utf8_string(
			bld,
			bytes_ptr("group\u{0000}".view_bytes()),
			bytes_ptr(name_cstr.view_bytes()),
			0,
		) != 0
		and OSSL_PARAM_BLD_push_BN(
			bld,
			bytes_ptr("priv\u{0000}".view_bytes()),
			d,
		) != 0
		and OSSL_PARAM_BLD_push_octet_string(
			bld,
			bytes_ptr("pub\u{0000}".view_bytes()),
			pub_buf.as_const(),
			pub_len,
		) != 0
	) {
		params = OSSL_PARAM_BLD_to_param(bld)
	}
	if pub_buf != null { free(pub_buf) }
	OSSL_PARAM_BLD_free(bld)

	p_nn := params
	var fromdata Ptr[EvpPkeyCtx]? = null
	if p_nn != null {
		fromdata = EVP_PKEY_CTX_new_from_name(
			null,
			bytes_ptr("EC\u{0000}".view_bytes()),
			null,
		)
	}

	f_nn := fromdata
	var key Ptr[EvpPkey]? = null

	if f_nn != null and p_nn != null {
		if (
			EVP_PKEY_fromdata_init(f_nn) != 1
			or EVP_PKEY_fromdata(
				f_nn,
				pointer_to(key),
				to_cint(EVP_PKEY_KEYPAIR),
				p_nn,
			) != 1
		) {
			EVP_PKEY_free(key)
			key = null
		}
	}

	EVP_PKEY_CTX_free(f_nn)
	OSSL_PARAM_free(p_nn)
	return key
}

fn ec_private_scalar(inner ConstPtr[UInt8], inner_len UInt) Ptr[Bignum]? {
	if inner_len <= 0 { return null }

	ibytes := msrt_bytes_from_ptr(inner, inner_len)
	if first_element(ibytes) != inner_len { return null }

	seq := read_der_tlv(ibytes, 0, inner_len)
	if not seq.ok or seq.tag != V_ASN1_SEQUENCE { return null }

	seq_end UInt := seq.content_start + seq.content_len
	ver := read_der_tlv(ibytes, seq.content_start, seq_end)
	if (
		not ver.ok
		or ver.tag != V_ASN1_INTEGER
		or ver.content_len != 1
		or ibytes.get(ver.content_start).to_int() != 1
	) {
		return null
	}

	scalar := read_der_tlv(ibytes, ver.next, seq_end)
	if (
		not scalar.ok
		or scalar.tag != V_ASN1_OCTET_STRING
		or scalar.content_len <= 0
		or scalar.content_len > 66
	) {
		return null
	}

	return BN_bin2bn(
		bytes_ptr(
			ibytes.view(
				scalar.content_start,
				scalar.content_start + scalar.content_len,
			)
		),
		to_cint(scalar.content_len),
		null,
	)
}

fn parse_ec_private(inner ConstPtr[UInt8], inner_len UInt, curve Int) ParsedKey {
	bad := ParsedKey(key: null, kind: K_NONE)
	name_cstr := curve_name_cstr(curve)
	if name_cstr == null { return bad }

	scalar := ec_private_scalar(inner, inner_len)
	if scalar == null { return bad }

	k0 := ec_pair_from_scalar(scalar.as_const(), curve, name_cstr)
	BN_clear_free(scalar)
	if k0 == null { return bad }

	check := EVP_PKEY_CTX_new(k0, null)
	valid := check != null and EVP_PKEY_private_check(check) == 1
	EVP_PKEY_CTX_free(check)

	if not valid {
		EVP_PKEY_free(k0)
		return bad
	}

	return ParsedKey(kind: curve_kind(curve), key: k0)
}

fn rsa_private_valid(key Ptr[EvpPkey], der Bytes, len UInt) Bool {
	check := EVP_PKEY_CTX_new(key, null)
	valid := check != null and EVP_PKEY_check(check) == 1
	EVP_PKEY_CTX_free(check)
	if not valid { return false }

	again := EVP_PKEY2PKCS8(key)
	if again == null { return false }

	var enc Ptr[UInt8]? = null
	n := i2d_PKCS8_PRIV_KEY_INFO(again, pointer_to(enc)).to_int()
	PKCS8_PRIV_KEY_INFO_free(again)
	return der_equal(enc, n, der, len, true)
}

type ParsedKey {
	kind Int
	key Ptr[EvpPkey]?
}

fn parse_private(v Bytes) ParsedKey {
	bad := ParsedKey(key: null, kind: K_NONE)
	len UInt := first_element(v)
	if len == 0 { return bad }

	if len == 48 {
		if bytes_match_25519_pkcs8(v, 0x6e) {
			k := EVP_PKEY_new_raw_private_key(
				to_cint(EVP_PKEY_X25519),
				null,
				bytes_ptr(v.view(16, 48)),
				32,
			)
			if k != null { return ParsedKey(key: k, kind: K_X25519) }
		}

		if bytes_match_25519_pkcs8(v, 0x70) {
			k := EVP_PKEY_new_raw_private_key(
				to_cint(EVP_PKEY_ED25519),
				null,
				bytes_ptr(v.view(16, 48)),
				32,
			)
			if k != null { return ParsedKey(key: k, kind: K_ED25519) }
		}
	}

	raw := malloc(to_csize(len))
	if raw == null { return bad }

	void memcpy(raw, bytes_ptr(v), to_csize(len))

	u8 ConstPtr[UInt8] := raw.as_const()
	info_raw := crypto_d2i_pkcs8(u8, len)
	OPENSSL_cleanse(raw, to_csize(len))
	free(raw)
	if info_raw == null { return bad }

	info Ptr[Pkcs8PrivKeyInfo] := info_raw
	var alg_oid ConstPtr[Asn1Object]? = null
	var inner ConstPtr[UInt8]? = null
	var inner_len CInt = 0
	var alg ConstPtr[X509Algor]? = null

	if (
		PKCS8_pkey_get0(
			pointer_to(alg_oid),
			pointer_to(inner),
			pointer_to(inner_len),
			pointer_to(alg),
			info,
		) == 0
	) {
		PKCS8_PRIV_KEY_INFO_free(info)
		return bad
	}

	var param_type CInt = 0
	var param ConstPtr[Void]? = null
	alg_nn := alg
	if alg_nn != null {
		X509_ALGOR_get0(
			pointer_to(alg_oid),
			pointer_to(param_type),
			pointer_to(param),
			alg_nn,
		)
	}

	if OBJ_obj2nid(alg_oid).to_int() == EVP_PKEY_EC {
		var curve = NID_UNDEF
		param_nn := param

		if param_type.to_int() == V_ASN1_OBJECT and param_nn != null {
			oid ConstPtr[Asn1Object] := param_nn
			curve = OBJ_obj2nid(oid).to_int()
		}

		inner_nn := inner
		var res = bad
		if inner_nn != null {
			res = parse_ec_private(inner_nn, inner_len.to_int(), curve)
		}
		PKCS8_PRIV_KEY_INFO_free(info)
		return res
	}

	key := EVP_PKCS82PKEY(info)
	PKCS8_PRIV_KEY_INFO_free(info)
	if key == null { return bad }
	if (
		EVP_PKEY_get_base_id(key).to_int() == EVP_PKEY_RSA
		and rsa_private_valid(key, v, len)
	) {
		return ParsedKey(key: key, kind: K_RSA)
	}

	EVP_PKEY_free(key)
	return bad
}

fn parse_public(v Bytes) ParsedKey {
	bad := ParsedKey(key: null, kind: K_NONE)
	vlen := v.length()

	if vlen == 44 {
		if bytes_match_25519_spki(v, 0x6e) {
			k := EVP_PKEY_new_raw_public_key(
				to_cint(EVP_PKEY_X25519),
				null,
				bytes_ptr(v.view(12, 44)),
				32,
			)
			if k != null { return ParsedKey(key: k, kind: K_X25519) }
		}

		if bytes_match_25519_spki(v, 0x70) {
			k := EVP_PKEY_new_raw_public_key(
				to_cint(EVP_PKEY_ED25519),
				null,
				bytes_ptr(v.view(12, 44)),
				32,
			)
			if k != null { return ParsedKey(key: k, kind: K_ED25519) }
		}
	}

	if vlen == 0 { return bad }

	raw := malloc(to_csize(vlen))
	if raw == null { return bad }

	void memcpy(raw, bytes_ptr(v), to_csize(vlen))

	u8 ConstPtr[UInt8] := raw.as_const()
	key_raw := crypto_d2i_pubkey(u8, vlen)
	free(raw)
	if key_raw == null { return bad }

	key Ptr[EvpPkey] := key_raw
	var enc Ptr[UInt8]? = null
	n := i2d_PUBKEY(key, pointer_to(enc)).to_int()
	canonical := der_equal(enc, n, v, vlen, false)
	id := EVP_PKEY_get_base_id(key).to_int()
	var kind = K_NONE

	if canonical and id == EVP_PKEY_EC {
		kind = ec_kind(key)
	} else if canonical and id == EVP_PKEY_RSA {
		kind = K_RSA
	}

	if kind == K_NONE {
		EVP_PKEY_free(key)
		return bad
	}

	return ParsedKey(key: key, kind: kind)
}

fn export_pkcs8(key Ptr[EvpPkey]) Bytes! {
	info := EVP_PKEY2PKCS8(key)
	if info == null { return error(crypto_invalid_input()) }

	var der Ptr[UInt8]? = null
	n UInt := i2d_PKCS8_PRIV_KEY_INFO(info, pointer_to(der)).to_int()
	PKCS8_PRIV_KEY_INFO_free(info)

	der_nn := der

	if n <= 0 or der_nn == null {
		if der_nn != null {
			CRYPTO_clear_free(der_nn, to_csize(if n > 0 { n } else { 0 }), null, 0)
		}
		return error(crypto_invalid_input())
	}

	out := msrt_bytes_from_ptr(der_nn.as_const(), n)
	CRYPTO_clear_free(der_nn, to_csize(n), null, 0)
	return ok(out)
}

// ---- Key Generation & Public Export ----

export fn crypto_ecdsa_generate(curve Curve) Bytes! {
	cidx := curve_index(curve)

	if cidx == 3 {
		k_raw := malloc(32)
		if k_raw == null { return error(crypto_invalid_input()) }

		if RAND_bytes(k_raw, 32) != 1 {
			free(k_raw)
			return error(crypto_invalid_input())
		}

		u8 Ptr[UInt8] := k_raw
		k_bytes := msrt_bytes_from_ptr(u8.as_const(), 32)
		OPENSSL_cleanse(k_raw, 32)
		free(k_raw)

		var out = BytesBuilder()
		append_pkcs8_25519_prefix(out, 0x6e)
		out.append_bytes(k_bytes)
		return ok(out.build())
	}

	nid := match cidx {
		0 => NID_P256
		1 => NID_P384
		2 => NID_P521
		_ => NID_UNDEF
	}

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

	k_nn := key

	if not gen_ok or k_nn == null {
		EVP_PKEY_free(k_nn)
		return error(crypto_invalid_input())
	}

	res := export_pkcs8(k_nn)
	EVP_PKEY_free(k_nn)
	return res
}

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

	k_nn := key

	if not gen_ok or k_nn == null {
		EVP_PKEY_free(k_nn)
		return error(crypto_invalid_input())
	}

	res := export_pkcs8(k_nn)
	EVP_PKEY_free(k_nn)
	return res
}

export fn crypto_public_key_der(private_key Bytes) Bytes! {
	parsed := parse_private(private_key)
	key := parsed.key
	if key == null { return error(crypto_invalid_input()) }

	if parsed.kind == K_X25519 or parsed.kind == K_ED25519 {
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

		u8 Ptr[UInt8] := pub_raw
		pub_bytes := msrt_bytes_from_ptr(u8.as_const(), n.to_int() or 0)
		free(pub_raw)

		var out = BytesBuilder()
		append_spki_25519_prefix(out, if parsed.kind == K_X25519 { 0x6e } else { 0x70 })
		out.append_bytes(pub_bytes)
		return ok(out.build())
	}

	var der Ptr[UInt8]? = null
	n UInt := i2d_PUBKEY(key, pointer_to(der)).to_int()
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

// ---- ECDSA and ECDH ----

export fn crypto_ecdsa_sign(private_key Bytes, alg HashAlgorithm, data Bytes) Bytes! {
	md := md_of(alg_index(alg))
	if md == null { return error(crypto_unsupported()) }

	parsed := parse_private(private_key)
	key := parsed.key

	if (
		key == null
		or (
			parsed.kind != K_P256
			and parsed.kind != K_P384
			and parsed.kind != K_P521
		)
	) {
		EVP_PKEY_free(key)
		return error(crypto_invalid_input())
	}

	digest_buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	sig_buf := malloc(160)
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest_buf == null or sig_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		if digest_buf != null { free(digest_buf) }
		if sig_buf != null { free(sig_buf) }
		return error(crypto_invalid_input())
	}

	var dn UInt32 = 0
	var sn CSize = 160
	is_ok := (
		EVP_Digest(
			bytes_ptr(data),
			to_csize(data.length()),
			digest_buf,
			pointer_to(dn),
			md,
			null,
		) != 0
		and EVP_PKEY_sign_init(ctx) == 1
		and EVP_PKEY_sign(
			ctx,
			sig_buf,
			pointer_to(sn),
			digest_buf.as_const(),
			to_csize(dn.to_int()),
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)
	free(digest_buf)

	if not is_ok {
		free(sig_buf)
		return error(crypto_invalid_input())
	}

	u8 Ptr[UInt8] := sig_buf
	out := msrt_bytes_from_ptr(u8.as_const(), sn.to_int() or 0)
	free(sig_buf)
	return ok(out)
}

export fn crypto_ecdsa_verify(
	public_key Bytes,
	alg HashAlgorithm,
	data,
	signature Bytes,
) Bool {
	md := md_of(alg_index(alg))
	if md == null { return false }

	parsed := parse_public(public_key)
	key := parsed.key

	if (
		key == null
		or (
			parsed.kind != K_P256
			and parsed.kind != K_P384
			and parsed.kind != K_P521
		)
	) {
		EVP_PKEY_free(key)
		return false
	}

	digest_buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		if digest_buf != null { free(digest_buf) }
		return false
	}

	var dn UInt32 = 0
	is_ok := (
		EVP_Digest(
			bytes_ptr(data),
			to_csize(data.length()),
			digest_buf,
			pointer_to(dn),
			md,
			null,
		) != 0
		and EVP_PKEY_verify_init(ctx) == 1
		and EVP_PKEY_verify(
			ctx,
			bytes_ptr(signature),
			to_csize(signature.length()),
			digest_buf.as_const(),
			to_csize(dn.to_int()),
		) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)
	free(digest_buf)
	return is_ok
}

export fn crypto_ecdh_shared_secret(private_key, peer_public_key Bytes) Bytes! {
	mine := parse_private(private_key)
	theirs := parse_public(peer_public_key)
	a := mine.key
	b := theirs.key

	if (
		a == null
		or b == null
		or mine.kind != theirs.kind
		or mine.kind == K_RSA
		or mine.kind == K_ED25519
	) {
		EVP_PKEY_free(a)
		EVP_PKEY_free(b)
		return error(crypto_invalid_input())
	}

	secret_buf := malloc(66)
	ctx := EVP_PKEY_CTX_new(a, null)

	if secret_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(a)
		EVP_PKEY_free(b)
		if secret_buf != null { free(secret_buf) }
		return error(crypto_invalid_input())
	}

	var n CSize = 66
	var is_ok = (
		EVP_PKEY_derive_init(ctx) == 1
		and EVP_PKEY_derive_set_peer(ctx, b) == 1
		and EVP_PKEY_derive(ctx, secret_buf, pointer_to(n)) == 1
	)
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(a)
	EVP_PKEY_free(b)

	if not is_ok {
		OPENSSL_cleanse(secret_buf, 66)
		free(secret_buf)
		return error(crypto_invalid_input())
	}

	u8 Ptr[UInt8] := secret_buf
	out := msrt_bytes_from_ptr(u8.as_const(), n.to_int() or 0)
	OPENSSL_cleanse(secret_buf, 66)
	free(secret_buf)

	if mine.kind == K_X25519 {
		var any = 0

		for i in 0..out.length() {
			if out.get(i).to_int() != 0 {
				any = 1
				break
			}
		}

		if any == 0 { return error(crypto_invalid_input()) }
	}

	return ok(out)
}

// ---- RSA ----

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

	max_sig := EVP_PKEY_get_size(key).to_int()

	if max_sig <= 0 {
		EVP_PKEY_free(key)
		return error(crypto_invalid_input())
	}

	digest_buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	sig_buf := malloc(to_csize(max_sig))
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest_buf == null or sig_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		if digest_buf != null { free(digest_buf) }
		if sig_buf != null { free(sig_buf) }
		return error(crypto_invalid_input())
	}

	var dn UInt32 = 0
	var sn CSize = to_csize(max_sig)
	pad := if pss { RSA_PKCS1_PSS_PADDING } else { RSA_PKCS1_PADDING }
	var is_ok = (
		EVP_Digest(
			bytes_ptr(data),
			to_csize(data.length()),
			digest_buf,
			pointer_to(dn),
			md,
			null,
		) != 0
		and EVP_PKEY_sign_init(ctx) == 1
		and EVP_PKEY_CTX_set_rsa_padding(ctx, to_cint(pad)) == 1
		and EVP_PKEY_CTX_set_signature_md(ctx, md) == 1
	)
	if is_ok and pss {
		is_ok = (
			EVP_PKEY_CTX_set_rsa_pss_saltlen(
				ctx,
				to_cint(RSA_PSS_SALTLEN_DIGEST),
			) == 1
			and EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1
		)
	}
	if is_ok {
		is_ok = (
			EVP_PKEY_sign(
				ctx,
				sig_buf,
				pointer_to(sn),
				digest_buf.as_const(),
				to_csize(dn.to_int()),
			) == 1
		)
	}
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)
	free(digest_buf)

	if not is_ok {
		free(sig_buf)
		return error(crypto_invalid_input())
	}

	u8 Ptr[UInt8] := sig_buf
	out := msrt_bytes_from_ptr(u8.as_const(), sn.to_int() or 0)
	free(sig_buf)
	return ok(out)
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

	digest_buf := malloc(to_csize(EVP_MAX_MD_SIZE))
	ctx := EVP_PKEY_CTX_new(key, null)

	if digest_buf == null or ctx == null {
		EVP_PKEY_CTX_free(ctx)
		EVP_PKEY_free(key)
		if digest_buf != null { free(digest_buf) }
		return false
	}

	var dn UInt32 = 0
	pad := if pss { RSA_PKCS1_PSS_PADDING } else { RSA_PKCS1_PADDING }
	var is_ok = (
		EVP_Digest(
			bytes_ptr(data),
			to_csize(data.length()),
			digest_buf,
			pointer_to(dn),
			md,
			null,
		) != 0
		and EVP_PKEY_verify_init(ctx) == 1
		and EVP_PKEY_CTX_set_rsa_padding(ctx, to_cint(pad)) == 1
		and EVP_PKEY_CTX_set_signature_md(ctx, md) == 1
	)
	if is_ok and pss {
		is_ok = (
			EVP_PKEY_CTX_set_rsa_pss_saltlen(
				ctx,
				to_cint(RSA_PSS_SALTLEN_DIGEST),
			) == 1
			and EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, md) == 1
		)
	}
	if is_ok {
		is_ok = (
			EVP_PKEY_verify(
				ctx,
				bytes_ptr(signature),
				to_csize(signature.length()),
				digest_buf.as_const(),
				to_csize(dn.to_int()),
			) == 1
		)
	}
	EVP_PKEY_CTX_free(ctx)
	EVP_PKEY_free(key)
	free(digest_buf)
	return is_ok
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
		if buf != null { free(buf) }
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

	u8 Ptr[UInt8] := buf
	out := msrt_bytes_from_ptr(u8.as_const(), n.to_int() or 0)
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
		if buf != null { free(buf) }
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

	n_int UInt := n.to_int() or 0
	u8 Ptr[UInt8] := buf
	out := msrt_bytes_from_ptr(u8.as_const(), n_int)
	OPENSSL_cleanse(buf, n)
	free(buf)
	return ok(out)
}
