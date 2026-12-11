// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CLong, CUInt, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	TlsInfo, TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_cint from "@std/internal/c/int.ms",
	NativeHandle, NativeNetwork, msstd_net_tls_upgrade from "@std/internal/net/net.ms",
	net_connect, net_listen from "@std/internal/net/rt.ms",
	signed from "@std/internal/runtime/count.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, nanos_left from "@std/internal/time/clock.ms",
	Bio,
	EvpPkey,
	OpensslStack,
	Ssl,
	SslCipher,
	SslCtx,
	SslMethod,
	TlsCtx,
	X509,
	X509Store from "@std/internal/tls/openssl.ms",
)

SSL_VERIFY_PEER := 0x01
SSL_VERIFY_FAIL_IF_NO_PEER_CERT := 0x02

extern fn TLS_server_method() ConstPtr[SslMethod]?

extern fn TLS_client_method() ConstPtr[SslMethod]?

extern fn SSL_CTX_new(meth ConstPtr[SslMethod]) Ptr[SslCtx]?

extern fn SSL_CTX_free(ctx Ptr[SslCtx]?) Void

extern fn SSL_CTX_get_cert_store(ctx Ptr[SslCtx]) Ptr[X509Store]?

extern fn SSL_CTX_use_certificate(ctx Ptr[SslCtx], x Ptr[X509]) CInt

extern fn SSL_CTX_use_PrivateKey(ctx Ptr[SslCtx], pkey Ptr[EvpPkey]) CInt

extern fn SSL_CTX_check_private_key(ctx ConstPtr[SslCtx]) CInt

extern fn SSL_CTX_set_verify(ctx Ptr[SslCtx], mode CInt, cb Ptr[UInt8]?) Void

extern fn SSL_version(s ConstPtr[Ssl]) CInt

extern fn SSL_get_current_cipher(s ConstPtr[Ssl]) ConstPtr[SslCipher]?

extern fn SSL_CIPHER_get_protocol_id(c ConstPtr[SslCipher]) UInt16

extern fn SSL_get0_alpn_selected(
	s ConstPtr[Ssl], data Ptr[ConstPtr[UInt8]?], len Ptr[CUInt]
) Void

extern fn SSL_get1_peer_certificate(s ConstPtr[Ssl]) Ptr[X509]?

extern fn SSL_get_peer_cert_chain(s ConstPtr[Ssl]) ConstPtr[OpensslStack]?

extern fn BIO_new_mem_buf(buf ConstPtr[UInt8], len CInt) Ptr[Bio]?

extern fn BIO_free(a Ptr[Bio]?) CInt

extern fn PEM_read_bio_X509(bp Ptr[Bio], x, cb, u Ptr[UInt8]?) Ptr[X509]?

extern fn PEM_read_bio_PrivateKey(bp Ptr[Bio], x, cb, u Ptr[UInt8]?) Ptr[EvpPkey]?

extern fn X509_free(a Ptr[X509]?) Void

extern fn X509_dup(x Ptr[X509]) Ptr[X509]?

extern fn X509_cmp(a, b ConstPtr[X509]) CInt

extern fn X509_STORE_add_cert(xs Ptr[X509Store], x Ptr[X509]) CInt

extern fn EVP_PKEY_free(pkey Ptr[EvpPkey]?) Void

extern fn OPENSSL_sk_num(st ConstPtr[OpensslStack]) CInt

extern fn OPENSSL_sk_value(st ConstPtr[OpensslStack], i CInt) Ptr[X509]?

extern fn i2d_X509(x Ptr[X509], out Ptr[Ptr[UInt8]?]?) CInt

extern fn CRYPTO_free(ptr Ptr[UInt8]?, file ConstPtr[UInt8]?, line CInt) Void

extern fn ERR_clear_error() Void

extern fn ms_net_tls_ctx_setup(ssl_ctx Ptr[SslCtx], server UInt8) Void

extern fn SSL_CTX_ctrl(ctx Ptr[SslCtx], cmd CInt, larg CLong, parg Ptr[X509]) CLong

// OpenSSL's SSL_CTRL_EXTRA_CHAIN_CERT: SSL_CTX_add_extra_chain_cert is this macro.
SSL_CTRL_EXTRA_CHAIN_CERT CInt := 14

extern fn ms_net_tls_ctx_system_roots(ssl_ctx Ptr[SslCtx]) CInt

extern fn ms_net_tls_ctx_wrap(
	ssl_ctx Ptr[SslCtx], has_alpn, server UInt8, alpn ConstPtr[UInt8]?, alpn_len UInt64
) Ptr[TlsCtx]?

extern fn ms_net_tls_ctx_release(ctx Ptr[TlsCtx]?) Void

extern fn ms_net_ssl_verified(ssl ConstPtr[Ssl]) UInt8

extern fn ms_net_conn_ssl(h NativeHandle) Ptr[Ssl]?

extern fn ms_net_listener_set_tls(listener NativeHandle, ctx Ptr[TlsCtx]?) Void

extern fn msstd_net_handle_close(handle NativeHandle) Void

fn usable_name(name &String) Bool {
	raw := name.view_bytes()
	return not raw.is_empty() and raw.index_of_byte(0) == null
}

type RawSslCtxGuard {
	ctx Ptr[SslCtx]?
}

fn move RawSslCtxGuard.close() Void! {
	ctx := self.ctx
	self.ctx = null
	if ctx != null { SSL_CTX_free(ctx) }
}

fn var RawSslCtxGuard.take() Ptr[SslCtx]? {
	ctx := self.ctx
	self.ctx = null
	return ctx
}

export type TlsCtxGuard {
	ctx Ptr[TlsCtx]?
}

fn move TlsCtxGuard.close() Void! {
	ctx := self.ctx
	self.ctx = null
	if ctx != null { ms_net_tls_ctx_release(ctx) }
}

fn var TlsCtxGuard.take() Ptr[TlsCtx]? {
	ctx := self.ctx
	self.ctx = null
	return ctx
}

type BioGuard {
	bio Ptr[Bio]?
}

fn move BioGuard.close() Void! {
	b := self.bio
	self.bio = null
	if b != null { void BIO_free(b) }
}

type TlsConnGuard {
	conn NativeHandle
	close_on_drop Bool
}

fn move TlsConnGuard.close() Void! {
	if self.close_on_drop {
		msstd_net_handle_close(self.conn)
	}
}

fn bio_from_text(text &String) Ptr[Bio]? {
	raw := text.view_bytes()
	n := raw.length()
	if n == 0 or n > 0x7fffffff { return null }

	return BIO_new_mem_buf(bytes_ptr(raw), to_cint(signed(n)))
}

fn add_pem_roots(ssl_ctx Ptr[SslCtx], roots_pem &String) Bool {
	store := SSL_CTX_get_cert_store(ssl_ctx)
	if store == null { return false }

	bg := BioGuard(bio: bio_from_text(roots_pem))
	bio := bg.bio
	if bio == null { return false }

	var count = 0
	var ok = true

	while ok {
		cert := PEM_read_bio_X509(bio, null, null, null)
		if cert == null { break }

		count += 1
		if X509_STORE_add_cert(store, cert).to_int() != 1 { ok = false }
		X509_free(cert)
	}

	ERR_clear_error()
	return ok and count > 0
}

// Adds each further certificate of `cert_bio` to the chain of `ssl_ctx`; false when one
// cannot be added.
fn add_chain_certs(ssl_ctx Ptr[SslCtx], cert_bio Ptr[Bio]) Bool {
	while true {
		extra := PEM_read_bio_X509(cert_bio, null, null, null)
		if extra == null { return true }

		dup := X509_dup(extra)
		X509_free(extra)
		if dup == null { return false }

		if SSL_CTX_ctrl(ssl_ctx, SSL_CTRL_EXTRA_CHAIN_CERT, 0, dup).to_int() != 1 {
			X509_free(dup)
			return false
		}
	}
}

// Sets the private key read from `key_bio`, which must match the certificate.
fn use_private_key(ssl_ctx Ptr[SslCtx], key_bio Ptr[Bio]) Bool {
	pkey := PEM_read_bio_PrivateKey(key_bio, null, null, null)

	if pkey == null {
		ERR_clear_error()
		return false
	}

	key_ok := (
		SSL_CTX_use_PrivateKey(ssl_ctx, pkey).to_int() == 1
		and SSL_CTX_check_private_key(ssl_ctx.as_const()).to_int() == 1
	)
	EVP_PKEY_free(pkey)
	return key_ok
}

fn use_identity(ssl_ctx Ptr[SslCtx], cert_pem, key_pem &String) Bool {
	cert_bg := BioGuard(bio: bio_from_text(cert_pem))
	key_bg := BioGuard(bio: bio_from_text(key_pem))
	cert_bio := cert_bg.bio
	key_bio := key_bg.bio
	if cert_bio == null or key_bio == null { return false }

	leaf := PEM_read_bio_X509(cert_bio, null, null, null)

	if leaf == null {
		ERR_clear_error()
		return false
	}

	var ok = SSL_CTX_use_certificate(ssl_ctx, leaf).to_int() == 1
	X509_free(leaf)
	if ok { ok = add_chain_certs(ssl_ctx, cert_bio) }
	ERR_clear_error()
	if not ok { return false }

	return use_private_key(ssl_ctx, key_bio)
}

fn encode_alpn(names &List[String]) Bytes? {
	var total UInt = 0
	var out = BytesBuilder()

	for name in names {
		raw := name.view_bytes()
		n := raw.length()
		if n == 0 or n > 255 or total > 65535 - 1 - n { return null }

		out.append(n.to_uint8() or 0)
		out.append_bytes(raw)
		total += 1 + n
	}

	return out.build()
}

// Loads the trust roots: `options.roots_pem` when given, else the system roots.
fn use_roots(ssl_ctx Ptr[SslCtx], options &TlsOptions) Bool {
	if options.roots_pem.is_empty() {
		return ms_net_tls_ctx_system_roots(ssl_ctx).to_int() == 1
	}
	return add_pem_roots(ssl_ctx, options.roots_pem)
}

// A server's certificate, and the roots it checks client certificates against when it
// asks for them.
fn configure_server(ssl_ctx Ptr[SslCtx], options &TlsOptions) Bool {
	if not use_identity(ssl_ctx, options.certificate_pem, options.private_key_pem) {
		return false
	}
	if options.roots_pem.is_empty() and not options.require_client_certificate {
		return true
	}
	if not use_roots(ssl_ctx, options) { return false }

	mode := if options.require_client_certificate {
		SSL_VERIFY_PEER + SSL_VERIFY_FAIL_IF_NO_PEER_CERT
	} else {
		SSL_VERIFY_PEER
	}
	SSL_CTX_set_verify(ssl_ctx, to_cint(mode), null)
	return true
}

// A client's optional certificate, and the roots it checks the server against.
fn configure_client(ssl_ctx Ptr[SslCtx], options &TlsOptions) Bool {
	if (
		not options.certificate_pem.is_empty()
		and not use_identity(ssl_ctx, options.certificate_pem, options.private_key_pem)
	) {
		return false
	}
	return use_roots(ssl_ctx, options)
}

// The wire form of the ALPN names, empty for none, or null when a name is unusable.
fn alpn_wire(options &TlsOptions) Bytes? {
	if options.alpn.is_empty() { return Bytes() }
	return encode_alpn(options.alpn)
}

fn flag_byte(on Bool) UInt8 {
	return (if on { 1 } else { 0 }).to_uint8() or 0
}

// Applies the certificates, roots and verification for the side `server` selects.
fn configure_ctx(ssl_ctx Ptr[SslCtx], server Bool, options &TlsOptions) Bool {
	if server { return configure_server(ssl_ctx, options) }
	return configure_client(ssl_ctx, options)
}

export fn tls_build_ctx(server Bool, options &TlsOptions) Ptr[TlsCtx]? {
	if not server and options.require_client_certificate { return null }

	meth := if server { TLS_server_method() } else { TLS_client_method() }
	if meth == null { return null }

	var raw_guard = RawSslCtxGuard(ctx: SSL_CTX_new(meth))
	ssl_ctx := raw_guard.ctx
	if ssl_ctx == null { return null }

	ms_net_tls_ctx_setup(ssl_ctx, flag_byte(server))

	if not configure_ctx(ssl_ctx, server, options) {
		ERR_clear_error()
		return null
	}

	wire := alpn_wire(options)
	if wire == null { return null }

	taken_ssl := raw_guard.take()
	if taken_ssl == null { return null }

	has_flag := flag_byte(not wire.is_empty())
	srv_flag := flag_byte(server)
	if wire.is_empty() {
		return ms_net_tls_ctx_wrap(taken_ssl, has_flag, srv_flag, null, 0)
	}

	return ms_net_tls_ctx_wrap(
		taken_ssl, has_flag, srv_flag, bytes_ptr(wire), wire.length()
	)
}

fn cert_der(cert Ptr[X509]) Bytes? {
	var der Ptr[UInt8]? = null
	n := i2d_X509(cert, pointer_to(der)).to_int()
	der_nn := der

	if n <= 0 or der_nn == null {
		if der_nn != null { CRYPTO_free(der_nn, null, 0) }
		return null
	}

	out := msrt_bytes_from_ptr(der_nn.as_const(), n.to_uint64() or 0)
	CRYPTO_free(der_nn, null, 0)
	return out
}

fn tls_cipher_suite(cipher ConstPtr[SslCipher]?) Int {
	if cipher == null { return 0 }
	return SSL_CIPHER_get_protocol_id(cipher).to_int()
}

fn tls_alpn(raw ConstPtr[UInt8]?, raw_len CUInt) String {
	if raw == null or raw_len <= 0 { return "" }
	return msrt_bytes_from_ptr(raw, raw_len.to_uint64()).decode_utf8() or ""
}

// Whether the first certificate of `chain` is `leaf`.
fn chain_starts_with(chain ConstPtr[OpensslStack], leaf Ptr[X509]) Bool {
	first := OPENSSL_sk_value(chain, 0) or leaf
	return X509_cmp(first.as_const(), leaf.as_const()).to_int() == 0
}

// The DER of `leaf` as a list of one, or of none when there is no leaf.
fn leaf_certificates(leaf Ptr[X509]?) List[Bytes] {
	var out List[Bytes] = []
	if leaf == null { return out }

	d := cert_der(leaf)
	if d != null { out.append(d) }
	return out
}

// The DER certificates of the peer: its leaf unless the chain starts with it, then the
// chain.
fn peer_certificates(leaf Ptr[X509]?, chain ConstPtr[OpensslStack]?) List[Bytes] {
	if chain == null { return leaf_certificates(leaf) }

	chain_len := OPENSSL_sk_num(chain).to_int()
	in_chain := leaf != null and chain_len > 0 and chain_starts_with(chain, leaf)
	var out = if in_chain { List[Bytes]() } else { leaf_certificates(leaf) }

	for i in 0..chain_len {
		c := OPENSSL_sk_value(chain, to_cint(i))
		if c == null { continue }

		d := cert_der(c)
		if d != null { out.append(d) }
	}

	return out
}

export fn tls_info_of(handle &NativeHandle) TlsInfo! {
	ssl := ms_net_conn_ssl(handle)
	if ssl == null { return error(invalid_input()) }

	c_ssl := ssl.as_const()
	version := SSL_version(c_ssl).to_int()
	cipher_suite := tls_cipher_suite(SSL_get_current_cipher(c_ssl))
	var alpn_ptr ConstPtr[UInt8]? = null
	var alpn_len CUInt = 0
	SSL_get0_alpn_selected(c_ssl, pointer_to(alpn_ptr), pointer_to(alpn_len))

	alpn := tls_alpn(alpn_ptr, alpn_len)
	leaf := SSL_get1_peer_certificate(c_ssl)
	peer_certs := peer_certificates(leaf, SSL_get_peer_cert_chain(c_ssl))
	if leaf != null { X509_free(leaf) }

	verified := ms_net_ssl_verified(c_ssl) != 0
	return ok(TlsInfo(
		version: version, cipher_suite: cipher_suite, alpn: alpn,
		peer_certificates: peer_certs, verified: verified
	))
}

export fn tls_start(
	handle &NativeHandle, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(handle, ctx, options.server_name, true, timeout)
}

export fn tls_accept(
	handle &NativeHandle, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	guard := TlsCtxGuard(ctx: tls_build_ctx(true, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(handle, ctx, "", true, timeout)
}

export fn tls_connect(
	net &NativeNetwork, address &String, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	started := monotonic_ns()
	var conn_guard = TlsConnGuard(
		conn: net_connect(net, address, timeout)?, close_on_drop: true
	)
	var rem_timeout Duration? = null

	if timeout != null {
		limit := timeout.to_nanoseconds()
		if limit >= 0 {
			rem_timeout = nanoseconds(
				clamp_int(nanos_left(started, limit.to_uint64() or 0))
			)
		}
	}

	upgraded := msstd_net_tls_upgrade(
		conn_guard.conn, ctx, options.server_name, false, rem_timeout
	)?
	conn_guard.close_on_drop = false
	return ok(upgraded)
}

export fn tls_listen(
	net &NativeNetwork, address &String, options &TlsOptions
) NativeHandle! {
	var guard = TlsCtxGuard(ctx: tls_build_ctx(true, options))
	if guard.ctx == null { return error(invalid_input()) }

	listener := net_listen(net, address)?
	ms_net_listener_set_tls(listener, guard.take())
	return ok(listener)
}
