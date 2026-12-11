// ms: allow_effect ffi

import (
	CInt, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	X509, X509Store from "@std/internal/tls/openssl.ms",
)

extern fn d2i_X509(a Ptr[X509]?, pp Ptr[ConstPtr[UInt8]?], length Int32) Ptr[X509]?

extern fn X509_free(a Ptr[X509]?) Void

extern fn X509_STORE_load_store(xs Ptr[X509Store], store ConstPtr[UInt8]) CInt

export fn tls_d2i_x509(u8 ConstPtr[UInt8], len Int) Ptr[X509]? {
	n := len.to_int32()
	if n == null { return null }

	var p ConstPtr[UInt8]? = u8
	cert := d2i_X509(null, pointer_to(p), n)
	p_end := p
	if cert == null { return null }

	if p_end == null or ((p_end.address() - u8.address()).to_int() or -1) != len {
		X509_free(cert)
		return null
	}

	return cert
}

export fn tls_trust_system(store Ptr[X509Store]) Void {
	void X509_STORE_load_store(
		store, bytes_ptr("org.openssl.winstore://\u{0000}".view_bytes())
	)
}
