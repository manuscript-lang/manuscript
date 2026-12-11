// ms: allow_effect ffi

// The OpenSSL objects the standard library holds by pointer, and the OpenSSL calls more
// than one module makes. Each object is opaque: Manuscript only passes it back to
// OpenSSL.
import CInt, CSize, ConstPtr, Ptr from "@std/c.ms"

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

export extern fn EVP_MD_CTX_free(ctx Ptr[EvpMdCtx]?) Void

export extern fn EVP_MD_CTX_new() Ptr[EvpMdCtx]?

export extern fn EVP_PKEY_CTX_free(ctx Ptr[EvpPkeyCtx]?) Void

export extern fn EVP_PKEY_CTX_new(pkey Ptr[EvpPkey], impl Ptr[Engine]?) Ptr[EvpPkeyCtx]?

export extern fn EVP_PKEY_CTX_new_from_name(
	libctx Ptr[OsslLibCtx]?, name ConstPtr[UInt8], propq ConstPtr[UInt8]?
) Ptr[EvpPkeyCtx]?

export extern fn EVP_PKEY_CTX_set_rsa_mgf1_md(ctx Ptr[EvpPkeyCtx], md Ptr[EvpMd]) CInt

export extern fn EVP_PKEY_CTX_set_rsa_padding(ctx Ptr[EvpPkeyCtx], pad CInt) CInt

export extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

export extern fn EVP_PKEY_generate(ctx Ptr[EvpPkeyCtx], ppkey Ptr[Ptr[EvpPkey]?]) CInt

export extern fn EVP_PKEY_get_raw_public_key(
	pkey Ptr[EvpPkey], pub Ptr[UInt8], len Ptr[CSize]
) CInt

export extern fn EVP_PKEY_get_size(pkey Ptr[EvpPkey]) CInt

export extern fn EVP_PKEY_keygen_init(ctx Ptr[EvpPkeyCtx]) CInt

export extern fn EVP_PKEY_new_raw_private_key(
	key_type CInt, impl Ptr[Engine]?, priv ConstPtr[UInt8], len CSize
) Ptr[EvpPkey]?

export extern fn EVP_PKEY_new_raw_public_key(
	key_type CInt, impl Ptr[Engine]?, pub ConstPtr[UInt8], len CSize
) Ptr[EvpPkey]?

export extern fn EVP_PKEY_public_check(ctx Ptr[EvpPkeyCtx]) CInt

export extern fn OPENSSL_cleanse(ptr Ptr[UInt8], len CSize) Void

export extern fn OPENSSL_sk_num(st ConstPtr[OpensslStack]) CInt

export extern fn OSSL_PARAM_BLD_free(bld Ptr[OsslParamBld]?) Void

export extern fn OSSL_PARAM_BLD_new() Ptr[OsslParamBld]?

export extern fn OSSL_PARAM_BLD_push_utf8_string(
	bld Ptr[OsslParamBld], key, buf ConstPtr[UInt8], bsize CSize
) CInt

export extern fn OSSL_PARAM_BLD_to_param(bld Ptr[OsslParamBld]) Ptr[OsslParam]?

export extern fn OSSL_PARAM_free(params Ptr[OsslParam]?) Void

export extern fn PKCS8_PRIV_KEY_INFO_free(a Ptr[Pkcs8PrivKeyInfo]?) Void

// ms: allow MSL143 RAND_bytes fills a buffer of any C type: bytes, or an Int
export extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

export extern fn X509_STORE_add_cert(xs Ptr[X509Store], x Ptr[X509]) CInt

export extern fn X509_free(a Ptr[X509]?) Void

export extern fn i2d_PUBKEY(a Ptr[EvpPkey], pp Ptr[Ptr[UInt8]?]) CInt
