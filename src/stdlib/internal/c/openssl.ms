// ms: allow_effect ffi

// The OpenSSL objects the standard library holds by pointer, and the OpenSSL calls more
// than one module makes. Each object is opaque: Manuscript only passes it back to
// OpenSSL.
import CInt, ConstPtr, Ptr from "@std/c.ms"

// OpenSSL key-type and curve identifiers (`EVP_PKEY_*`, `NID_*`).
export EVP_PKEY_ED25519 := 1087
export NID_UNDEF := 0
export NID_P256 := 415
export NID_P384 := 715
export NID_P521 := 716

// An ENGINE: always null, as OpenSSL 3 selects providers instead.
export extern type Engine

// An OSSL_LIB_CTX: always null, the default library context.
export extern type OsslLibCtx

export extern type EvpPkey

export extern type Pkcs8PrivKeyInfo

export extern type EvpPkeyCtx

export extern type EvpMd

export extern type EvpMdCtx

export extern type OsslParamBld

export extern type OsslParam

export extern type SslCtx

export extern type Ssl

export extern type SslMethod

export extern type SslCipher

export extern type X509

export extern type X509Store

export extern type X509Name

export extern type X509NameEntry

export extern type Asn1Time

export extern type Asn1String

export extern type Asn1Object

export extern type Bio

export extern type OpensslStack

export extern type GeneralNames

// The wrapper the runtime builds around an SslCtx and its ALPN list
// (`ms_net_tls_ctx_wrap`).
export extern type TlsCtx

export extern type X509StoreCtx

export extern type X509VerifyParam

export extern fn CRYPTO_free(ptr Ptr[UInt8]?, file ConstPtr[UInt8]?, line CInt) Void

export extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

export extern fn OPENSSL_sk_num(st ConstPtr[OpensslStack]) CInt

// ms: allow MSL143 RAND_bytes fills a buffer of any C type: bytes, or an Int
export extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

export extern fn X509_STORE_add_cert(xs Ptr[X509Store], x Ptr[X509]) CInt

export extern fn X509_free(a Ptr[X509]?) Void
