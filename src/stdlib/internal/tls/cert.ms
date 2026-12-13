// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	base64_decode from "@std/data/encoding.ms",
	CertificateInfo from "@std/net/tls.ms",
	Timestamp from "@std/time.ms",

	ms_cert_describe, ms_cert_verify from "@std/internal/abi/net.ms",
	MsCertInfo, MsDnEntry from "@std/internal/abi/types.ms",
	auth_failed, invalid_data, invalid_input,
	limit_exceeded from "@std/internal/runtime/errors.ms",
	ascii_alnum, ascii_space from "@std/internal/text/ascii.ms",
)

type PemRange {
	start, stop UInt
}

fn ascii_trim_range(s &Bytes, from, to UInt) PemRange {
	var start = from
	while start < to and ascii_space(s.get(start).to_int()) { start += 1 }

	var stop = to
	while stop > start and ascii_space(s.get(stop - 1).to_int()) { stop -= 1 }
	return PemRange(start: start, stop: stop)
}

// A read position in PEM text.
type PemCursor {
	raw &Bytes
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
fn var PemCursor.next_line() PemRange {
	n := self.raw.length()
	nl := self.raw.index_of_byte(b'\n', self.at) or n
	line := ascii_trim_range(self.raw, self.at, nl)
	self.at = if nl < n { nl + 1 } else { nl }
	return line
}

// The base64 text up to the END marker, with whitespace removed; empty when the block
// is unterminated, holds a header line, or has no text.
fn var PemCursor.read_body(end_marker &Bytes) String {
	var body = BytesBuilder()

	while not self.done() {
		r := self.next_line()
		line := self.raw.view(r.start, r.stop)
		if line == end_marker { return body.drain().decode_utf8() or "" }
		if line.index_of_byte(b':') != null { return "" }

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
	raw := pem.view_bytes()
	var cursor = PemCursor(raw: raw)
	begin_marker := "-----BEGIN CERTIFICATE-----".view_bytes()
	end_marker := "-----END CERTIFICATE-----".view_bytes()

	while true {
		cursor.skip_space()
		if cursor.done() { break }

		r := cursor.next_line()
		if raw.view(r.start, r.stop) != begin_marker { return error(invalid_data()) }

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

// One relative name of a distinguished name: an attribute with no short label, or a
// labelled type with its values.
enum DnRdn {
	Extra(attribute DnExtra)
	Named(label String, values List[Bytes])
}

fn needs_escape(c Int) Bool {
	return (c == 44 or c == 43 or c == 34 or c == 92 or c == 60 or c == 62 or c == 59)
}

fn escape_value(var out &BytesBuilder, value &Bytes) Void {
	n := value.length()

	for i in 0..n {
		c := value.get(i).to_int()
		edge := (c == 32 and (i == 0 or i + 1 == n)) or (c == 35 and i == 0)
		if needs_escape(c) or edge { out.append(b'\\') }
		out.append(c.to_uint8_wrapping())
	}
}

fn is_printable(c Int) Bool {
	if ascii_alnum(c) { return true }
	return " '()+,-./:=?".view_bytes().index_of_byte(c.to_uint8_wrapping()) != null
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
		header.append(n.to_uint8_wrapping())
		return
	}

	var digits List[UInt8] = []
	var rem = n

	while rem > 0 {
		digits.append((rem % 256).to_uint8_wrapping())
		rem /= 256
	}

	header.append((0x80 + digits.length()).to_uint8_wrapping())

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
	header.append((if is_plain_text(val) { 0x13 } else { 0x0c }).to_uint8_wrapping())
	append_der_length(header, n)

	hbytes := header.build()
	out.append_bytes(extra.oid.view_bytes())
	out.append(b'=')
	out.append(b'#')
	for i in 0..hbytes.length() {
		out.append_bytes(hbytes.get(i).to_hex().pad_start(2, "0").view_bytes())
	}
	for i in 0..n {
		out.append_bytes(val.get(i).to_hex().pad_start(2, "0").view_bytes())
	}
}

// The label of each attribute type that may repeat, in RFC 2253 order.
DN_GROUPS List[String] := ["C", "ST", "L", "STREET", "POSTALCODE", "O", "OU"]
DN_GROUP_OIDS Map[String, String] := {
	"2.5.4.6": "C", "2.5.4.8": "ST", "2.5.4.7": "L", "2.5.4.9": "STREET",
	"2.5.4.17": "POSTALCODE", "2.5.4.10": "O", "2.5.4.11": "OU"
}

// Attribute values of a name, split by the RFC 2253 order of their types.
type DnParts {
	groups Map[String, List[Bytes]] = Map[String, List[Bytes]]()
	extras List[DnExtra] = []
	common, serial Bytes?
}

fn var DnParts.add(oid String, val Bytes) Void {
	label := DN_GROUP_OIDS.get(oid)

	if label != null {
		if not self.groups.contains(label) { self.groups.add(label.clone(), []) }
		self.groups[label].append(val)
	} else if oid == "2.5.4.3" {
		self.common = val
	} else if oid == "2.5.4.5" {
		self.serial = val
	} else {
		self.extras.append(DnExtra(oid: oid, value: val))
	}
}

// The relative names in encounter order: unknown attributes, the grouped types, the
// common name, then the serial number.
fn DnParts.rdns() List[DnRdn] {
	var rdns = self.extras.map(e => DnRdn.Extra(e.clone()))

	for label in DN_GROUPS {
		values := self.groups.get(label)
		if values != null { rdns.append(DnRdn.Named(label.clone(), values.clone())) }
	}

	common := self.common
	if common != null { rdns.append(DnRdn.Named("CN", [common.clone()])) }

	serial := self.serial
	if serial != null { rdns.append(DnRdn.Named("SERIALNUMBER", [serial.clone()])) }
	return rdns
}

fn append_rdn(var out &BytesBuilder, rdn &DnRdn) Void {
	match rdn {
		Extra(attribute) => append_unknown_attribute(out, attribute)
		Named(label, values) => {
			for j in 0..values.length() {
				if j > 0 { out.append(b'+') }
				out.append_bytes(label.view_bytes())
				out.append(b'=')
				escape_value(out, values[j])
			}
		}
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
		if idx + 1 < rdns.length() { out.append(b',') }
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
