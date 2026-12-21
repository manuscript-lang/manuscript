// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Timestamp from "@std/time.ms",

	cert_describe, pem_certificates, verify_chain from "@std/internal/net/pem.ms",
	invalid_data, invalid_input from "@std/internal/runtime/errors.ms",
)

// Parsed certificate identity, validity range, and original DER bytes.
export type CertificateInfo {
	// The certificate subject as a distinguished-name string, such as
	// `CN=example.com,O=Example`.
	subject String
	// The issuing authority as a distinguished-name string, in the same format as
	// `subject`.
	issuer String
	// DNS subject alternative names in certificate order; empty when the certificate
	// has none.
	dns_names List[String]
	// Start of the validity period as a UTC Timestamp.
	not_before Timestamp
	// End of the validity period as a UTC Timestamp.
	not_after Timestamp
	// The certificate's binary DER encoding, as a copy independent of the PEM text.
	der Bytes
}

// Negotiated TLS version, cipher, protocol, and peer certificate information.
export type TlsInfo {
	// Negotiated protocol version as its numeric wire code, such as 771 (0x0303) for
	// TLS 1.2 or 772 (0x0304) for TLS 1.3.
	version Int
	// Negotiated cipher suite as its numeric IANA identifier, such as 4865 (0x1301) for
	// TLS_AES_128_GCM_SHA256.
	cipher_suite Int
	// The peer's presented certificates as DER bytes, leaf first; empty when the peer
	// sent none.
	peer_certificates List[Bytes]
	// True when the peer's certificate chain was verified against the configured roots;
	// False when no peer chain was verified.
	verified Bool
	// The application protocol both sides agreed on; null when none was negotiated.
	alpn String?
}

// Client or server TLS settings, including roots, certificates, and ALPN protocols.
export type TlsOptions {
	// Host name a TLS client sends for server name indication and matches against the
	// server certificate. HTTP and
	// WebSocket clients take the name from the URL host and ignore this field, and
	// servers do not use it.
	server_name String = ""
	// PEM certificates to trust. Clients use them instead of the system roots; servers
	// use them to verify client certificates. An empty string selects the system roots;
	// invalid PEM is rejected.
	roots_pem String = ""
	// PEM certificate chain this side presents, paired with `private_key_pem`. Servers
	// must supply it; clients supply it only for mutual TLS.
	certificate_pem String = ""
	// PEM private key matching `certificate_pem`. Both must be set together and match,
	// or setup fails.
	private_key_pem String = ""
	// Application-layer protocols to offer or accept, in preference order, such as `h2`
	// or `http/1.1`. Each must be 1 through 255 bytes; empty disables negotiation.
	alpn List[String] = []
	// Servers only: when True, a client must present a certificate that verifies
	// against `roots_pem`. Setting it on a client configuration is rejected.
	require_client_certificate Bool = false
}

// ---- Certificate parsing & verification ----

fn describe_der(der Bytes) CertificateInfo? {
	info := cert_describe(der)
	if info == null { return null }

	return CertificateInfo(
		subject: info.subject.clone(), issuer: info.issuer.clone(),
		dns_names: info.dns_names.clone(),
		not_before: Timestamp(seconds: info.not_before, nanos: 0),
		not_after: Timestamp(seconds: info.not_after, nanos: 0), der: der
	)
}

// Parses PEM certificates. When `max_certificates` is given and the text holds more,
// the call returns `EOVERFLOW` rather than a truncated list, and text that is not a PEM
// certificate returns
// `EBADMSG`.
export fn parse_certificates(
	pem &String, max_certificates UInt?
) List[CertificateInfo]! {
	ders := pem_certificates(pem, max_certificates)?
	var out List[CertificateInfo] = []

	for der in ders {
		info := describe_der(der)
		if info == null { return error(invalid_data()) }

		out.append(info)
	}

	return ok(out)
}

// Verifies a PEM certificate chain for `server_name` against the roots and name
// constraints, as of `now`. An empty `roots_pem` reads the system roots. An empty
// `server_name` returns `EINVAL`, and invalid PEM returns `EBADMSG`.
// ms: effect std.system.read
export fn verify_certificates(
	chain_pem, roots_pem, server_name &String, now &Timestamp
) Void! {
	return verify_chain(chain_pem, roots_pem, server_name, now.seconds)
}

// Verifies a PEM certificate chain for `server_name` against explicit `roots_pem` as of
// `now`, without reading the system roots. An empty `roots_pem` or `server_name`
// returns `EINVAL`, and invalid PEM returns `EBADMSG`.
export fn verify_certificates_with_roots(
	chain_pem, roots_pem, server_name &String, now &Timestamp
) Void! {
	if roots_pem.trim().is_empty() { return error(invalid_input()) }
	return verify_chain(chain_pem, roots_pem, server_name, now.seconds)
}
