// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	base64_decode from "@std/data/encoding.ms",
	CertificateInfo from "@std/net/tls.ms",
	Timestamp from "@std/time.ms",

	MsCertInfo, MsDnEntry from "@std/internal/abi.ms",
	auth_failed,
	invalid_data,
	invalid_input,
	limit_exceeded from "@std/internal/runtime/errors.ms",
	ascii_alnum, ascii_space, hex_lower_char from "@std/internal/text/ascii.ms",
)

extern fn ms_cert_describe(der Bytes, var info &MsCertInfo) Bool

extern fn ms_cert_verify(chain, roots List[Bytes], server_name String, now Int) Bool

fn ascii_trim_view(s &Bytes) Bytes {
	n := s.length()
	var start UInt = 0
	while start < n and ascii_space(s.get(start).to_int()) { start += 1 }

	var stop = n
	while stop > start and ascii_space(s.get(stop - 1).to_int()) { stop -= 1 }
	return s.view(start, stop).clone()
}

// A read position in trimmed PEM text.
type PemCursor {
	raw Bytes
	at UInt = 0
}

fn var PemCursor.skip_space() Void {
	n := self.raw.length()
	while self.at < n and ascii_space(self.raw.get(self.at).to_int()) {
		self.at += 1
	}
}

fn PemCursor.done() Bool {
	return self.at >= self.raw.length()
}

// The next line, trimmed; the cursor moves past its newline.
fn var PemCursor.next_line() Bytes {
	n := self.raw.length()
	nl := self.raw.index_of_byte(10, self.at) or n
	line := ascii_trim_view(self.raw.view(self.at, nl))
	self.at = if nl < n { nl + 1 } else { nl }
	return line
}

// The base64 text up to the END marker, with whitespace removed; empty when the block
// is unterminated, holds a header line, or has no text.
fn var PemCursor.read_body(end_marker &Bytes) String {
	var body = BytesBuilder()

	while not self.done() {
		line := self.next_line()
		if line == end_marker { return body.drain().decode_utf8() or "" }
		if line.index_of_byte(58) != null { return "" }

		for i in 0..line.length() {
			b := line.get(i)
			if not ascii_space(b.to_int()) { body.append(b) }
		}
	}

	return ""
}

fn decode_certificate(encoded &String) Bytes! {
	if encoded.is_empty() { return error(invalid_data()) }

	decoded := base64_decode(encoded, url_safe: false, max_bytes: null)

	if der := decoded {
		if der.is_empty() { return error(invalid_data()) }
		return ok(der)
	}

	return error(invalid_data())
}

fn pem_certificates(pem &String, max UInt?) List[Bytes]! {
	var ders List[Bytes] = []
	var cursor = PemCursor(raw: ascii_trim_view(pem.view_bytes()))
	begin_marker := "-----BEGIN CERTIFICATE-----".view_bytes()
	end_marker := "-----END CERTIFICATE-----".view_bytes()

	while true {
		cursor.skip_space()
		if cursor.done() { break }
		if cursor.next_line() != begin_marker { return error(invalid_data()) }

		der := decode_certificate(cursor.read_body(end_marker))?
		if max != null and ders.length() >= max { return error(limit_exceeded()) }

		ders.append(der)
	}

	return ok(ders)
}

// ---- Distinguished names (RFC 2253) ----

type DnExtra {
	oid String
	value Bytes
}

type DnRdn {
	is_extra Bool
	label String
	values List[Bytes]
	extra DnExtra?
}

fn needs_escape(c Int) Bool {
	return (c == 44 or c == 43 or c == 34 or c == 92 or c == 60 or c == 62 or c == 59)
}

fn escape_value(var out &BytesBuilder, value &Bytes) Void {
	n := value.length()

	for i in 0..n {
		c := value.get(i).to_int()
		edge := (c == 32 and (i == 0 or i + 1 == n)) or (c == 35 and i == 0)
		if needs_escape(c) or edge { out.append(92) }
		out.append(c.to_uint8() or 0)
	}
}

fn is_printable(c Int) Bool {
	if ascii_alnum(c) { return true }
	return " '()+,-./:=?".view_bytes().index_of_byte(c.to_uint8() or 0) != null
}

fn append_hex_byte(var out &BytesBuilder, b Int) Void {
	out.append(hex_lower_char(b / 16))
	out.append(hex_lower_char(b % 16))
}

fn is_plain_text(val &Bytes) Bool {
	for i in 0..val.length() {
		if not is_printable(val.get(i).to_int()) { return false }
	}
	return true
}

// Appends the DER length octets of `n`.
fn append_der_length(var header &BytesBuilder, n UInt) Void {
	if n < 128 {
		header.append(n.to_uint8() or 0)
		return
	}

	var digits List[UInt8] = []
	var rem = n

	while rem > 0 {
		digits.append((rem % 256).to_uint8() or 0)
		rem /= 256
	}

	header.append((0x80 + digits.length()).to_uint8() or 0)

	var k = digits.length()

	while k > 0 {
		k -= 1
		header.append(digits[k])
	}
}

fn append_unknown_attribute(var out &BytesBuilder, extra &DnExtra) Void {
	val := extra.value
	n := val.length()
	var header = BytesBuilder()
	header.append((if is_plain_text(val) { 0x13 } else { 0x0c }).to_uint8() or 0)
	append_der_length(header, n)

	hbytes := header.build()
	out.append_bytes(extra.oid.view_bytes())
	out.append(61)
	out.append(35)
	for i in 0..hbytes.length() {
		append_hex_byte(out, hbytes.get(i).to_int())
	}
	for i in 0..n {
		append_hex_byte(out, val.get(i).to_int())
	}
}

fn group_index_for_oid(oid &String) Int {
	if oid == "2.5.4.6" { return 0 }
	if oid == "2.5.4.8" { return 1 }
	if oid == "2.5.4.7" { return 2 }
	if oid == "2.5.4.9" { return 3 }
	if oid == "2.5.4.17" { return 4 }
	if oid == "2.5.4.10" { return 5 }
	if oid == "2.5.4.11" { return 6 }

	return -1
}

fn group_label(index Int) String {
	if index == 0 { return "C" }
	if index == 1 { return "ST" }
	if index == 2 { return "L" }
	if index == 3 { return "STREET" }
	if index == 4 { return "POSTALCODE" }
	if index == 5 { return "O" }

	return "OU"
}

// Attribute values of a name, split by the RFC 2253 order of their types.
type DnParts {
	groups List[List[Bytes]] = [[], [], [], [], [], [], []]
	common Bytes = Bytes([])
	has_common Bool = false
	serial Bytes = Bytes([])
	has_serial Bool = false
	extras List[DnExtra] = []
}

fn var DnParts.add(oid String, val Bytes) Void {
	g := group_index_for_oid(oid)

	if g >= 0 {
		self.groups[g].append(val)
	} else if oid == "2.5.4.3" {
		self.common = val
		self.has_common = true
	} else if oid == "2.5.4.5" {
		self.serial = val
		self.has_serial = true
	} else {
		self.extras.append(DnExtra(oid: oid, value: val))
	}
}

// The relative names in encounter order: unknown attributes, the grouped types, the
// common name, then the serial number.
fn DnParts.rdns() List[DnRdn] {
	var rdns = self.extras.map(
		e => DnRdn(is_extra: true, label: "", values: [], extra: e.clone())
	)
	for g in 0..7 {
		if not self.groups[g].is_empty() {
			rdns.append(DnRdn(
				is_extra: false, label: group_label(g), values: self.groups[g].clone(),
				extra: null
			))
		}
	}
	if self.has_common {
		rdns.append(DnRdn(
			is_extra: false, label: "CN", values: [self.common.clone()], extra: null
		))
	}
	if self.has_serial {
		rdns.append(DnRdn(
			is_extra: false, label: "SERIALNUMBER", values: [self.serial.clone()],
			extra: null
		))
	}
	return rdns
}

fn append_rdn(var out &BytesBuilder, rdn &DnRdn) Void {
	if rdn.is_extra {
		ex := rdn.extra
		if ex != null { append_unknown_attribute(out, ex) }
		return
	}

	for j in 0..rdn.values.length() {
		if j > 0 { out.append(43) }
		out.append_bytes(rdn.label.view_bytes())
		out.append(61)
		escape_value(out, rdn.values[j])
	}
}

fn dn_text(entries &List[MsDnEntry]) String {
	var parts = DnParts()
	for entry in entries {
		parts.add(entry.oid.clone(), entry.value.clone())
	}

	rdns := parts.rdns()
	var out = BytesBuilder()
	var idx = rdns.length()

	while idx > 0 {
		idx -= 1
		if idx + 1 < rdns.length() { out.append(44) }
		append_rdn(out, rdns[idx])
	}

	return out.drain().decode_utf8() or ""
}

// ---- Certificate parsing & verification ----

fn describe_der(der Bytes) CertificateInfo? {
	var info = MsCertInfo(
		subject: [], issuer: [], dns_names: [], not_before: 0, not_after: 0
	)
	if not ms_cert_describe(der, info) { return null }

	from := info.not_before
	to := info.not_after
	subject := dn_text(info.subject)
	issuer := dn_text(info.issuer)
	return CertificateInfo(
		subject: subject, issuer: issuer, dns_names: info.dns_names.clone(),
		not_before: Timestamp(seconds: from, nanos: 0),
		not_after: Timestamp(seconds: to, nanos: 0), der: der
	)
}

export fn tls_parse_certificates(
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

export fn tls_verify_certificates(
	chain_pem, roots_pem, server_name &String, now &Timestamp
) Void! {
	if server_name.is_empty() { return error(invalid_input()) }

	chain := pem_certificates(chain_pem, null)?
	if chain.is_empty() { return error(invalid_data()) }

	roots := pem_certificates(roots_pem, null)?
	if not ms_cert_verify(chain, roots, server_name, now.seconds) {
		return error(auth_failed())
	}
}
