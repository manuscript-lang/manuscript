// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CUInt, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	TlsInfo, TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	NativeConnection,
	NativeListener,
	NativeNetwork,
	msstd_net_tls_upgrade from "@std/internal/net.ms",
	net_connect, net_listen from "@std/internal/net_rt.ms",
)

SSL_VERIFY_PEER := 0x01
SSL_VERIFY_FAIL_IF_NO_PEER_CERT := 0x02

extern fn TLS_server_method() ConstPtr[Void]?

extern fn TLS_client_method() ConstPtr[Void]?

extern fn SSL_CTX_new(meth ConstPtr[Void]) Ptr[Void]?

extern fn SSL_CTX_free(ctx Ptr[Void]?) Void

extern fn SSL_CTX_get_cert_store(ctx Ptr[Void]) Ptr[Void]?

extern fn SSL_CTX_use_certificate(ctx, x Ptr[Void]) CInt

extern fn SSL_CTX_use_PrivateKey(ctx, pkey Ptr[Void]) CInt

extern fn SSL_CTX_check_private_key(ctx ConstPtr[Void]) CInt

extern fn SSL_CTX_set_verify(ctx Ptr[Void], mode CInt, cb Ptr[Void]?) Void

extern fn SSL_version(s ConstPtr[Void]) CInt

extern fn SSL_get_current_cipher(s ConstPtr[Void]) ConstPtr[Void]?

extern fn SSL_CIPHER_get_protocol_id(c ConstPtr[Void]) UInt16

extern fn SSL_get0_alpn_selected(
	s ConstPtr[Void],
	data Ptr[ConstPtr[UInt8]?],
	len Ptr[CUInt],
) Void

extern fn SSL_get1_peer_certificate(s ConstPtr[Void]) Ptr[Void]?

extern fn SSL_get_peer_cert_chain(s ConstPtr[Void]) ConstPtr[Void]?

extern fn BIO_new_mem_buf(buf ConstPtr[Void]?, len CInt) Ptr[Void]?

extern fn BIO_free(a Ptr[Void]?) CInt

extern fn PEM_read_bio_X509(bp Ptr[Void], x, cb, u Ptr[Void]?) Ptr[Void]?

extern fn PEM_read_bio_PrivateKey(bp Ptr[Void], x, cb, u Ptr[Void]?) Ptr[Void]?

extern fn X509_free(a Ptr[Void]?) Void

extern fn X509_dup(x Ptr[Void]) Ptr[Void]?

extern fn X509_cmp(a, b ConstPtr[Void]) CInt

extern fn X509_STORE_add_cert(xs, x Ptr[Void]) CInt

extern fn EVP_PKEY_free(pkey Ptr[Void]?) Void

extern fn OPENSSL_sk_num(st ConstPtr[Void]) CInt

extern fn OPENSSL_sk_value(st ConstPtr[Void], i CInt) Ptr[Void]?

extern fn i2d_X509(x Ptr[Void], out Ptr[Ptr[UInt8]?]?) CInt

extern fn CRYPTO_free(ptr Ptr[UInt8]?, file ConstPtr[UInt8]?, line CInt) Void

extern fn ERR_clear_error() Void

extern fn ms_net_tls_ctx_setup(ssl_ctx Ptr[Void], server UInt8) Void

extern fn ms_net_tls_ctx_add_chain(ssl_ctx, x509 Ptr[Void]) CInt

extern fn ms_net_tls_ctx_system_roots(ssl_ctx Ptr[Void]) CInt

extern fn ms_net_tls_ctx_wrap(
	ssl_ctx Ptr[Void],
	has_alpn,
	server UInt8,
	alpn ConstPtr[UInt8]?,
	alpn_len Int64,
) Ptr[Void]?

extern fn ms_net_tls_ctx_release(ctx Ptr[Void]?) Void

extern fn ms_net_ssl_verified(ssl ConstPtr[Void]) UInt8

extern fn ms_net_conn_ssl(h NativeConnection) Ptr[Void]?

extern fn ms_net_listener_set_tls(listener NativeListener, ctx Ptr[Void]?) Void

extern fn msstd_net_connection_close(handle NativeConnection) Void

extern fn ms_sys_monotonic_ns() Int

fn to_cint(v Int) CInt {
	return v.to_int32() or 0
}

fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn usable_name(name String) Bool {
	raw := name.view_bytes()
	return not raw.is_empty() and raw.index_of_byte(0) == null
}

type RawSslCtxGuard {
	ctx Ptr[Void]?
}

fn move RawSslCtxGuard.close() Void! {
	ctx := self.ctx
	self.ctx = null
	if ctx != null { SSL_CTX_free(ctx) }
}

fn var RawSslCtxGuard.take() Ptr[Void]? {
	ctx := self.ctx
	self.ctx = null
	return ctx
}

export type TlsCtxGuard {
	ctx Ptr[Void]?
}

fn move TlsCtxGuard.close() Void! {
	ctx := self.ctx
	self.ctx = null
	if ctx != null { ms_net_tls_ctx_release(ctx) }
}

fn var TlsCtxGuard.take() Ptr[Void]? {
	ctx := self.ctx
	self.ctx = null
	return ctx
}

type BioGuard {
	bio Ptr[Void]?
}

fn move BioGuard.close() Void! {
	b := self.bio
	self.bio = null
	if b != null { void BIO_free(b) }
}

type TlsConnGuard {
	conn NativeConnection
	close_on_drop Bool
}

fn move TlsConnGuard.close() Void! {
	if self.close_on_drop {
		msstd_net_connection_close(self.conn)
	}
}

fn bio_from_text(text String) Ptr[Void]? {
	raw := text.view_bytes()
	n := raw.length()
	if n == 0 or n > 0x7fffffff { return null }

	return BIO_new_mem_buf(bytes_ptr(raw), to_cint(n))
}

fn add_pem_roots(ssl_ctx Ptr[Void], roots_pem String) Bool {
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

fn use_identity(ssl_ctx Ptr[Void], cert_pem, key_pem String) Bool {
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

	while ok {
		extra := PEM_read_bio_X509(cert_bio, null, null, null)
		if extra == null { break }

		dup := X509_dup(extra)
		X509_free(extra)

		if dup == null {
			ok = false
			break
		}

		if ms_net_tls_ctx_add_chain(ssl_ctx, dup).to_int() != 1 {
			X509_free(dup)
			ok = false
		}
	}

	ERR_clear_error()
	if not ok { return false }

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

fn encode_alpn(names List[String]) Bytes? {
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

export fn tls_build_ctx(server Bool, options TlsOptions) Ptr[Void]? {
	if not server and options.require_client_certificate { return null }

	meth := if server { TLS_server_method() } else { TLS_client_method() }
	if meth == null { return null }

	var raw_guard = RawSslCtxGuard(ctx: SSL_CTX_new(meth))
	ssl_ctx := raw_guard.ctx
	if ssl_ctx == null { return null }

	ms_net_tls_ctx_setup(ssl_ctx, (if server { 1 } else { 0 }).to_uint8() or 0)

	if server {
		if not use_identity(ssl_ctx, options.certificate_pem, options.private_key_pem) {
			ERR_clear_error()
			return null
		}

		clients := (
			not options.roots_pem.is_empty()
			or options.require_client_certificate
		)

		if clients {
			roots_ok := if not options.roots_pem.is_empty() {
				add_pem_roots(ssl_ctx, options.roots_pem)
			} else {
				ms_net_tls_ctx_system_roots(ssl_ctx).to_int() == 1
			}

			if not roots_ok {
				ERR_clear_error()
				return null
			}

			mode := if options.require_client_certificate {
				SSL_VERIFY_PEER + SSL_VERIFY_FAIL_IF_NO_PEER_CERT
			} else {
				SSL_VERIFY_PEER
			}
			SSL_CTX_set_verify(ssl_ctx, to_cint(mode), null)
		}
	} else {
		if (
			not options.certificate_pem.is_empty()
			and not use_identity(
				ssl_ctx,
				options.certificate_pem,
				options.private_key_pem,
			)
		) {
			ERR_clear_error()
			return null
		}

		roots_ok := if not options.roots_pem.is_empty() {
			add_pem_roots(ssl_ctx, options.roots_pem)
		} else {
			ms_net_tls_ctx_system_roots(ssl_ctx).to_int() == 1
		}

		if not roots_ok {
			ERR_clear_error()
			return null
		}
	}

	has_alpn := not options.alpn.is_empty()
	var wire = Bytes()

	if has_alpn {
		encoded := encode_alpn(options.alpn)
		if encoded == null { return null }

		wire = encoded
	}

	taken_ssl := raw_guard.take()
	if taken_ssl == null { return null }

	has_flag := (if has_alpn { 1 } else { 0 }).to_uint8() or 0
	srv_flag := (if server { 1 } else { 0 }).to_uint8() or 0
	wrapped := if wire.is_empty() {
		ms_net_tls_ctx_wrap(taken_ssl, has_flag, srv_flag, null, 0)
	} else {
		ms_net_tls_ctx_wrap(
			taken_ssl,
			has_flag,
			srv_flag,
			bytes_ptr(wire),
			wire.length(),
		)
	}
	return wrapped
}

fn cert_der(cert Ptr[Void]) Bytes? {
	var der Ptr[UInt8]? = null
	n UInt := i2d_X509(cert, pointer_to(der)).to_int()
	der_nn := der

	if n <= 0 or der_nn == null {
		if der_nn != null { CRYPTO_free(der_nn, null, 0) }
		return null
	}

	out := msrt_bytes_from_ptr(der_nn.as_const(), n)
	CRYPTO_free(der_nn, null, 0)
	return out
}

fn tls_cipher_suite(cipher ConstPtr[Void]?) Int {
	if cipher == null { return 0 }
	return SSL_CIPHER_get_protocol_id(cipher).to_int()
}

fn tls_alpn(raw ConstPtr[UInt8]?, raw_len CUInt) String {
	if raw == null or raw_len <= 0 { return "" }
	return msrt_bytes_from_ptr(raw, raw_len.to_int()).decode_utf8() or ""
}

export fn tls_info_of(handle NativeConnection) TlsInfo! {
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
	chain := SSL_get_peer_cert_chain(c_ssl)
	var chain_len = 0
	var in_chain = false

	if chain != null {
		chain_len = OPENSSL_sk_num(chain).to_int()

		if leaf != null and chain_len > 0 {
			first := OPENSSL_sk_value(chain, 0) or leaf
			in_chain = X509_cmp(first.as_const(), leaf.as_const()).to_int() == 0
		}
	}

	var peer_certs List[Bytes] = []

	if leaf != null and not in_chain {
		d := cert_der(leaf)
		if d != null { peer_certs.append(d) }
	}

	if chain != null {
		for i in 0..chain_len {
			c := OPENSSL_sk_value(chain, to_cint(i))

			if c != null {
				d := cert_der(c)
				if d != null {
					peer_certs.append(d)
				}
			}
		}
	}

	if leaf != null { X509_free(leaf) }

	verified := ms_net_ssl_verified(c_ssl) != 0
	return ok(
		TlsInfo(
			version: version,
			cipher_suite: cipher_suite,
			alpn: alpn,
			peer_certificates: peer_certs,
			verified: verified,
		)
	)
}

export fn tls_start(
	handle NativeConnection,
	options TlsOptions,
	timeout Duration?,
) NativeConnection! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(handle, ctx, options.server_name, true, timeout)
}

export fn tls_accept(
	handle NativeConnection,
	options TlsOptions,
	timeout Duration?,
) NativeConnection! {
	guard := TlsCtxGuard(ctx: tls_build_ctx(true, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(handle, ctx, "", true, timeout)
}

export fn tls_connect(
	net NativeNetwork,
	address String,
	options TlsOptions,
	timeout Duration?,
) NativeConnection! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	started := ms_sys_monotonic_ns()
	var conn_guard = TlsConnGuard(
		conn: net_connect(net, address, timeout)?,
		close_on_drop: true,
	)
	var rem_timeout Duration? = null

	if timeout != null {
		limit := timeout.to_nanoseconds()

		if limit >= 0 {
			left := limit - (ms_sys_monotonic_ns() - started)
			rem_timeout = nanoseconds(if left > 0 { left } else { 0 })
		}
	}

	upgraded := msstd_net_tls_upgrade(
		conn_guard.conn,
		ctx,
		options.server_name,
		false,
		rem_timeout,
	)?
	conn_guard.close_on_drop = false
	return ok(upgraded)
}

export fn tls_listen(
	net NativeNetwork,
	address String,
	options TlsOptions,
) NativeListener! {
	var guard = TlsCtxGuard(ctx: tls_build_ctx(true, options))
	if guard.ctx == null { return error(invalid_input()) }

	listener := net_listen(net, address)?
	ms_net_listener_set_tls(listener, guard.take())
	return ok(listener)
}
