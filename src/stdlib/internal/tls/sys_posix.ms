// ms: allow_effect ffi

import (
	CInt, Ptr from "@std/c.ms",

	X509Store from "@std/internal/tls/openssl.ms",
)

extern fn X509_STORE_set_default_paths(xs Ptr[X509Store]) CInt

export fn tls_trust_system(store Ptr[X509Store]) Void {
	void X509_STORE_set_default_paths(store)
}
