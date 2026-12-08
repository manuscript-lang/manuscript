// ms: allow_effect ffi

import CInt, ConstPtr, Ptr, pointer_to from "@std/c.ms"

extern fn d2i_X509(a Ptr[Void]?, pp Ptr[ConstPtr[UInt8]?], length Int64) Ptr[Void]?

extern fn X509_free(a Ptr[Void]?) Void

extern fn X509_STORE_set_default_paths(xs Ptr[Void]) CInt

export fn tls_d2i_x509(u8 ConstPtr[UInt8], len Int) Ptr[Void]? {
	var p ConstPtr[UInt8]? = u8
	cert := d2i_X509(null, pointer_to(p), len)
	p_end := p
	if cert == null { return null }

	if p_end == null or ((p_end.address() - u8.address()).to_int() or -1) != len {
		X509_free(cert)
		return null
	}

	return cert
}

export fn tls_trust_system(store Ptr[Void]) Void {
	void X509_STORE_set_default_paths(store)
}
