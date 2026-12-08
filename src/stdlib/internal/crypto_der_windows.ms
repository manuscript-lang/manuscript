// ms: allow_effect ffi

import ConstPtr, Ptr, pointer_to from "@std/c.ms"

extern fn d2i_PKCS8_PRIV_KEY_INFO(
	a Ptr[Void]?,
	pp Ptr[ConstPtr[UInt8]?],
	length Int32,
) Ptr[Void]?

extern fn d2i_PUBKEY(a Ptr[Void]?, pp Ptr[ConstPtr[UInt8]?], length Int32) Ptr[Void]?

extern fn PKCS8_PRIV_KEY_INFO_free(a Ptr[Void]?) Void

extern fn EVP_PKEY_free(pkey Ptr[Void]?) Void

export fn crypto_d2i_pkcs8(u8 ConstPtr[UInt8], len Int) Ptr[Void]? {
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

export fn crypto_d2i_pubkey(u8 ConstPtr[UInt8], len Int) Ptr[Void]? {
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
