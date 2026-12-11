// ms: allow_effect ffi

import (
	CLong, ConstPtr, Ptr, pointer_to from "@std/c.ms",

	consumed_all from "@std/internal/c/bytes.ms",
	to_clong from "@std/internal/c/long.ms",
	EvpPkey, Pkcs8PrivKeyInfo from "@std/internal/crypto/ossl.ms",
)

extern fn d2i_PKCS8_PRIV_KEY_INFO(
	a Ptr[Pkcs8PrivKeyInfo]?, pp Ptr[ConstPtr[UInt8]?], length CLong
) Ptr[Pkcs8PrivKeyInfo]?

extern fn d2i_PUBKEY(
	a Ptr[EvpPkey]?, pp Ptr[ConstPtr[UInt8]?], length CLong
) Ptr[EvpPkey]?

extern fn PKCS8_PRIV_KEY_INFO_free(a Ptr[Pkcs8PrivKeyInfo]?) Void

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

export fn crypto_d2i_pkcs8(u8 ConstPtr[UInt8], len Int) Ptr[Pkcs8PrivKeyInfo]? {
	n := to_clong(len)
	if n == null { return null }

	var p ConstPtr[UInt8]? = u8
	info := d2i_PKCS8_PRIV_KEY_INFO(null, pointer_to(p), n)
	if info == null { return null }

	if not consumed_all(u8, p, len) {
		PKCS8_PRIV_KEY_INFO_free(info)
		return null
	}

	return info
}

export fn crypto_d2i_pubkey(u8 ConstPtr[UInt8], len Int) Ptr[EvpPkey]? {
	n := to_clong(len)
	if n == null { return null }

	var p ConstPtr[UInt8]? = u8
	key := d2i_PUBKEY(null, pointer_to(p), n)
	if key == null { return null }

	if not consumed_all(u8, p, len) {
		EVP_PKEY_free(key)
		return null
	}

	return key
}
