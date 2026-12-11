// OpenSSL objects shared by the crypto modules. Each is opaque: Manuscript only passes
// it back to OpenSSL.

// An ENGINE: always null, as OpenSSL 3 selects providers instead.
export extern type Engine

// An OSSL_LIB_CTX: always null, the default library context.
export extern type OsslLibCtx

export extern type EvpPkey

export extern type Pkcs8PrivKeyInfo
