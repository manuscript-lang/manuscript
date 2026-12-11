// ms: allow_effect ffi

import (
	ConstPtr, Ptr, pointer_to from "@std/c.ms",

	EvpPkey, Pkcs8PrivKeyInfo from "@std/internal/crypto/ossl.ms",
)

extern fn d2i_PKCS8_PRIV_KEY_INFO(
	a Ptr[Pkcs8PrivKeyInfo]?, pp Ptr[ConstPtr[UInt8]?], length Int32
) Ptr[Pkcs8PrivKeyInfo]?

extern fn d2i_PUBKEY(
	a Ptr[EvpPkey]?, pp Ptr[ConstPtr[UInt8]?], length Int32
) Ptr[EvpPkey]?

extern fn PKCS8_PRIV_KEY_INFO_free(a Ptr[Pkcs8PrivKeyInfo]?) Void

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

export fn crypto_d2i_pkcs8(u8 ConstPtr[UInt8], len Int) Ptr[Pkcs8PrivKeyInfo]? {
	n := len.to_int32()
	if n == null { return null }

	var p ConstPtr[UInt8]? = u8
	info := d2i_PKCS8_PRIV_KEY_INFO(null, pointer_to(p), n)
	p_end := p
	if info == null { return null }

	if p_end == null or ((p_end.address() - u8.address()).to_int() or -1) != len {
		PKCS8_PRIV_KEY_INFO_free(info)
		return null
	}

	return info
}

export fn crypto_d2i_pubkey(u8 ConstPtr[UInt8], len Int) Ptr[EvpPkey]? {
	n := len.to_int32()
	if n == null { return null }

	var p ConstPtr[UInt8]? = u8
	key := d2i_PUBKEY(null, pointer_to(p), n)
	p_end := p
	if key == null { return null }

	if p_end == null or ((p_end.address() - u8.address()).to_int() or -1) != len {
		EVP_PKEY_free(key)
		return null
	}

	return key
}
