// The OpenSSL objects the TLS modules hold by pointer. Each is opaque: Manuscript never
// reads its fields.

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

export extern type EvpPkey

export extern type OpensslStack

export extern type GeneralNames

// The wrapper the runtime builds around an SslCtx and its ALPN list
// (`ms_net_tls_ctx_wrap`).
export extern type TlsCtx

export extern type X509StoreCtx

export extern type X509VerifyParam
