// ms: allow_effect ffi

import (
	CInt, ConstPtr, Ptr, bytes_ptr from "@std/c.ms",

	X509Store from "@std/internal/tls/openssl.ms",
)

extern fn X509_STORE_load_store(xs Ptr[X509Store], store ConstPtr[UInt8]) CInt

export fn tls_trust_system(store Ptr[X509Store]) Void {
	void X509_STORE_load_store(
		store, bytes_ptr("org.openssl.winstore://\u{0000}".view_bytes())
	)
}
