// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CChar,
	CInt,
	CSize,
	CStr,
	CUInt,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_str,
	pointer_to from "@std/c.ms",
	base64_decode from "@std/data/encoding.ms",
	CertificateInfo from "@std/net/tls.ms",
	Timestamp from "@std/time.ms",

	memory_prefix, msrt_bytes_from_ptr, scratch from "@std/internal/c/bytes.ms",
	count_of, to_cint, to_csize from "@std/internal/c/int.ms",
	auth_failed,
	invalid_data,
	invalid_input,
	limit_exceeded from "@std/internal/runtime/errors.ms",
	hex_lower_char from "@std/internal/text/ascii.ms",
	Asn1Object,
	Asn1String,
	Asn1Time,
	OpensslStack,
	X509,
	X509Name,
	X509NameEntry,
	X509Store,
	X509StoreCtx,
	X509VerifyParam from "@std/internal/tls/openssl.ms",
	tls_d2i_x509, tls_trust_system from "@std/internal/tls/sys.ms",
)

NID_SUBJECT_ALT_NAME := 85
GEN_DNS := 2
X509_PURPOSE_SSL_SERVER := 2
X509_CHECK_FLAG_NEVER_CHECK_SUBJECT := 0x20

extern type OpenSslGeneralName {
	name_type CInt
	// ms: allow MSL143 a GENERAL_NAME union: the type of the value is named by `name_type`
	ptr Ptr[Void]?
}

// ms: allow MSL143 malloc returns memory with no C type
extern fn malloc(size CSize) Ptr[Void]?

// ms: allow MSL143 free takes memory of any C type
extern fn free(ptr Ptr[Void]?) Void

// ms: allow MSL143 memcpy copies memory of any C type
extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn X509_free(a Ptr[X509]?) Void

extern fn ASN1_TIME_set(s Ptr[Asn1Time]?, t Int64) Ptr[Asn1Time]?

extern fn ASN1_TIME_diff(pday, psec Ptr[CInt], from, to ConstPtr[Asn1Time]) CInt

extern fn ASN1_TIME_free(a Ptr[Asn1Time]?) Void

extern fn X509_get0_notBefore(x ConstPtr[X509]) ConstPtr[Asn1Time]?

extern fn X509_get0_notAfter(x ConstPtr[X509]) ConstPtr[Asn1Time]?

extern fn X509_get_subject_name(a ConstPtr[X509]) ConstPtr[X509Name]?

extern fn X509_get_issuer_name(a ConstPtr[X509]) ConstPtr[X509Name]?

extern fn X509_NAME_entry_count(name ConstPtr[X509Name]) CInt

extern fn X509_NAME_get_entry(
	name ConstPtr[X509Name], loc CInt
) ConstPtr[X509NameEntry]?

extern fn X509_NAME_ENTRY_get_data(ne ConstPtr[X509NameEntry]) ConstPtr[Asn1String]?

extern fn X509_NAME_ENTRY_get_object(ne ConstPtr[X509NameEntry]) ConstPtr[Asn1Object]?

extern fn ASN1_STRING_to_UTF8(out Ptr[Ptr[UInt8]?], in_str ConstPtr[Asn1String]) CInt

extern fn ASN1_STRING_get0_data(x ConstPtr[Asn1String]) ConstPtr[UInt8]?

extern fn ASN1_STRING_length(x ConstPtr[Asn1String]) CInt

extern fn OBJ_obj2txt(
	buf Ptr[UInt8], buf_len CInt, a ConstPtr[Asn1Object], no_name CInt
) CInt

extern fn CRYPTO_free(ptr Ptr[UInt8]?, file ConstPtr[UInt8]?, line CInt) Void

extern fn X509_get_ext_d2i(
	x ConstPtr[X509], nid CInt, crit, idx Ptr[CInt]?
) Ptr[OpensslStack]?

extern fn GENERAL_NAMES_free(a Ptr[OpensslStack]?) Void

extern fn OPENSSL_sk_new_null() Ptr[OpensslStack]?

// ms: allow MSL143 a stack holds elements of any C type
extern fn OPENSSL_sk_push(st Ptr[OpensslStack], data Ptr[Void]) CInt

extern fn OPENSSL_sk_num(st ConstPtr[OpensslStack]) CInt

// ms: allow MSL143 a stack holds elements of any C type; the caller types the result
extern fn OPENSSL_sk_value(st ConstPtr[OpensslStack], i CInt) Ptr[Void]?

extern fn OPENSSL_sk_free(st Ptr[OpensslStack]?) Void

extern fn X509_STORE_new() Ptr[X509Store]?

extern fn X509_STORE_free(v Ptr[X509Store]?) Void

extern fn X509_STORE_add_cert(xs Ptr[X509Store], x Ptr[X509]) CInt

extern fn X509_STORE_CTX_new() Ptr[X509StoreCtx]?

extern fn X509_STORE_CTX_free(ctx Ptr[X509StoreCtx]?) Void

extern fn X509_STORE_CTX_init(
	ctx Ptr[X509StoreCtx], store Ptr[X509Store], x509 Ptr[X509], chain Ptr[OpensslStack]
) CInt

extern fn X509_STORE_CTX_get0_param(ctx Ptr[X509StoreCtx]) Ptr[X509VerifyParam]?

extern fn X509_VERIFY_PARAM_set_time(param Ptr[X509VerifyParam], t Int64) Void

extern fn X509_VERIFY_PARAM_set_purpose(param Ptr[X509VerifyParam], purpose CInt) CInt

extern fn X509_VERIFY_PARAM_set_hostflags(param Ptr[X509VerifyParam], flags CUInt) Void

extern fn X509_VERIFY_PARAM_set1_host(
	param Ptr[X509VerifyParam], name ConstPtr[CChar], namelen CSize
) CInt

extern fn X509_VERIFY_PARAM_set1_ip_asc(
	param Ptr[X509VerifyParam], ipasc ConstPtr[CChar]
) CInt

extern fn X509_verify_cert(ctx Ptr[X509StoreCtx]) CInt

extern fn a2i_IPADDRESS(ipasc ConstPtr[CChar]) Ptr[Asn1String]?

extern fn ASN1_OCTET_STRING_free(a Ptr[Asn1String]?) Void

fn to_cuint(v Int) CUInt {
	return v.to_uint32() or 0
}

// ---- PEM certificates ----

fn is_ascii_space(b Int) Bool {
	return b == 32 or (b >= 9 and b <= 13)
}

fn ascii_trim_view(s &Bytes) Bytes {
	n := s.length()
	var start UInt = 0
	while start < n and is_ascii_space(s.get(start).to_int()) { start += 1 }

	var stop = n
	while stop > start and is_ascii_space(s.get(stop - 1).to_int()) { stop -= 1 }
	return s.view(start, stop).clone()
}

fn find_newline(s &Bytes, at UInt) UInt {
	n := s.length()
	var i = at

	while i < n {
		if s.get(i).to_int() == 10 { return i }

		i += 1
	}

	return n
}

// A read position in trimmed PEM text.
type PemCursor {
	raw Bytes
	at UInt = 0
}

fn var PemCursor.skip_space() Void {
	n := self.raw.length()
	while self.at < n and is_ascii_space(self.raw.get(self.at).to_int()) {
		self.at += 1
	}
}

fn PemCursor.done() Bool {
	return self.at >= self.raw.length()
}

// The next line, trimmed; the cursor moves past its newline.
fn var PemCursor.next_line() Bytes {
	n := self.raw.length()
	nl := find_newline(self.raw, self.at)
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
			if not is_ascii_space(b.to_int()) { body.append(b) }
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
	if (c >= 48 and c <= 57) or (c >= 97 and c <= 122) or (c >= 65 and c <= 90) {
		return true
	}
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

// The UTF-8 text of an attribute value, or null when OpenSSL cannot convert it.
fn entry_value(data ConstPtr[Asn1String]) Bytes? {
	var utf8 Ptr[UInt8]? = null
	len := ASN1_STRING_to_UTF8(pointer_to(utf8), data).to_int()
	uptr := utf8

	if len < 0 {
		if uptr != null { CRYPTO_free(uptr, null, to_cint(0)) }
		return null
	}

	var val = Bytes([])

	if uptr != null {
		if len > 0 { val = msrt_bytes_from_ptr(uptr.as_const(), count_of(len)) }
		CRYPTO_free(uptr, null, to_cint(0))
	}

	return val
}

// The dotted text of an attribute type.
fn entry_oid(obj ConstPtr[Asn1Object]) String {
	oid := scratch(80)
	n := OBJ_obj2txt(oid.pointer(), to_cint(80), obj, to_cint(1)).to_int()
	if n <= 0 { return "" }

	// OBJ_obj2txt returns the full length and truncates the text to fit with its NUL.
	return memory_prefix(oid, count_of(if n < 80 { n } else { 79 })).decode_utf8() or ""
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

fn var DnParts.add_entry(entry ConstPtr[X509NameEntry]) Void {
	data := X509_NAME_ENTRY_get_data(entry)
	if data == null { return }

	val := entry_value(data)
	if val == null { return }

	obj := X509_NAME_ENTRY_get_object(entry)
	if obj == null { return }

	self.add(entry_oid(obj), val)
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

fn dn_text(name ConstPtr[X509Name]?) String {
	if name == null { return "" }

	var parts = DnParts()
	count := X509_NAME_entry_count(name).to_int()

	for i in 0..count {
		entry := X509_NAME_get_entry(name, to_cint(i))
		if entry != null { parts.add_entry(entry) }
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

fn asn1_time_seconds(time ConstPtr[Asn1Time]?) Int? {
	if time == null { return null }

	epoch := ASN1_TIME_set(null, 0)
	if epoch == null { return null }

	var days CInt = 0
	var secs CInt = 0
	ok := (
		ASN1_TIME_diff(
			pointer_to(days), pointer_to(secs), epoch.as_const(), time
		).to_int() == 1
	)
	ASN1_TIME_free(epoch)
	if not ok { return null }

	return days.to_int() * 86400 + secs.to_int()
}

fn dns_names_of(cert ConstPtr[X509]) List[String] {
	var out List[String] = []
	names := X509_get_ext_d2i(cert, to_cint(NID_SUBJECT_ALT_NAME), null, null)
	if names == null { return out }

	count := OPENSSL_sk_num(names.as_const()).to_int()

	for i in 0..count {
		item := OPENSSL_sk_value(names.as_const(), to_cint(i))
		if item == null { continue }

		gptr Ptr[OpenSslGeneralName] := item
		g := gptr.read()
		if g.name_type.to_int() != GEN_DNS { continue }

		dname := g.ptr
		if dname == null { continue }

		len := ASN1_STRING_length(dname.as_const()).to_int()
		dptr := ASN1_STRING_get0_data(dname.as_const())

		if len > 0 and dptr != null {
			out.append(msrt_bytes_from_ptr(dptr, count_of(len)).decode_utf8() or "")
		} else if len == 0 {
			out.append("")
		}
	}

	GENERAL_NAMES_free(names)
	return out
}

fn parse_x509_der(der &Bytes) Ptr[X509]? {
	len := der.length()
	if len == 0 { return null }

	raw := malloc(to_csize(len))
	if raw == null { return null }

	void memcpy(raw, bytes_ptr(der), to_csize(len))

	u8 ConstPtr[UInt8] := raw.as_const()
	cert := tls_d2i_x509(u8, len.to_int() or 0)
	free(raw)
	return cert
}

fn describe_der(der Bytes) CertificateInfo? {
	cert := parse_x509_der(der)
	if cert == null { return null }

	from := asn1_time_seconds(X509_get0_notBefore(cert.as_const()))
	to := asn1_time_seconds(X509_get0_notAfter(cert.as_const()))

	if from == null or to == null {
		X509_free(cert)
		return null
	}

	subject := dn_text(X509_get_subject_name(cert.as_const()))
	issuer := dn_text(X509_get_issuer_name(cert.as_const()))
	dns_names := dns_names_of(cert.as_const())
	X509_free(cert)
	return CertificateInfo(
		subject: subject, issuer: issuer, dns_names: dns_names,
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

type X509StackGuard {
	stack Ptr[OpensslStack]?
}

fn move X509StackGuard.close() Void! {
	st := self.stack
	self.stack = null

	if st != null {
		count := OPENSSL_sk_num(st.as_const()).to_int()

		for i in 0..count {
			cert := OPENSSL_sk_value(st.as_const(), to_cint(i))
			if cert != null { X509_free(cert) }
		}

		OPENSSL_sk_free(st)
	}
}

type VerifyGuard {
	ctx Ptr[X509StoreCtx]?
	store Ptr[X509Store]?
}

fn move VerifyGuard.close() Void! {
	ctx := self.ctx
	self.ctx = null
	if ctx != null { X509_STORE_CTX_free(ctx) }

	store := self.store
	self.store = null
	if store != null { X509_STORE_free(store) }
}

fn set_verify_name(param Ptr[X509VerifyParam], server_name &String) Bool {
	bracketed := (
		server_name.length() >= 2 and server_name.starts_with("[")
		and server_name.ends_with("]")
	)
	trim UInt := if bracketed { 1 } else { 0 }
	name := server_name.slice(trim, server_name.length() - trim)
	if host := c_str(name) { return set_verify_host(param, host) }

	return false
}

fn set_verify_host(param Ptr[X509VerifyParam], host &CStr) Bool {
	ip := a2i_IPADDRESS(host.pointer())

	if ip != null {
		ASN1_OCTET_STRING_free(ip)
		return X509_VERIFY_PARAM_set1_ip_asc(param, host.pointer()).to_int() == 1
	}

	X509_VERIFY_PARAM_set_hostflags(
		param, to_cuint(X509_CHECK_FLAG_NEVER_CHECK_SUBJECT)
	)
	return (
		X509_VERIFY_PARAM_set1_host(
			param, host.pointer(), to_csize(host.length())
		).to_int() == 1
	)
}

// Parses and pushes every certificate of `chain` onto `stack`; the first is the leaf,
// returned. Null when the stack is missing or any certificate fails to parse.
fn push_chain(stack Ptr[OpensslStack]?, chain &List[Bytes]) Ptr[X509]? {
	if stack == null { return null }

	var leaf Ptr[X509]? = null

	for i in 0..chain.length() {
		cert := parse_x509_der(chain[i])
		if cert == null { return null }

		if i == 0 { leaf = cert }
		void OPENSSL_sk_push(stack, cert)
	}

	return leaf
}

// Adds the trust anchors to `store`, or the system roots when there are none.
fn load_roots(store Ptr[X509Store]?, roots &List[Bytes]) Bool {
	if store == null { return false }

	for root_der in roots {
		anchor := parse_x509_der(root_der)
		if anchor == null { return false }

		added := X509_STORE_add_cert(store, anchor).to_int() == 1
		X509_free(anchor)
		if not added { return false }
	}

	if roots.is_empty() { tls_trust_system(store) }
	return true
}

fn run_verify(
	guard &VerifyGuard, leaf Ptr[X509], untrusted Ptr[OpensslStack], now &Timestamp,
	server_name &String
) Bool {
	ctx := guard.ctx
	store := guard.store
	if store == null or ctx == null { return false }
	if X509_STORE_CTX_init(ctx, store, leaf, untrusted).to_int() != 1 { return false }

	param := X509_STORE_CTX_get0_param(ctx)
	if param == null { return false }

	X509_VERIFY_PARAM_set_time(param, now.seconds)
	void X509_VERIFY_PARAM_set_purpose(param, to_cint(X509_PURPOSE_SSL_SERVER))
	if not set_verify_name(param, server_name) { return false }

	return X509_verify_cert(ctx).to_int() == 1
}

export fn tls_verify_certificates(
	chain_pem, roots_pem, server_name &String, now &Timestamp
) Void! {
	if server_name.is_empty() { return error(invalid_input()) }

	chain := pem_certificates(chain_pem, null)?
	if chain.is_empty() { return error(invalid_data()) }

	roots := pem_certificates(roots_pem, null)?
	stack_guard := X509StackGuard(stack: OPENSSL_sk_new_null())
	untrusted := stack_guard.stack
	leaf := push_chain(untrusted, chain)
	if leaf == null or untrusted == null { return error(auth_failed()) }

	verify_guard := VerifyGuard(ctx: X509_STORE_CTX_new(), store: X509_STORE_new())
	if not load_roots(verify_guard.store, roots) { return error(auth_failed()) }
	if not run_verify(verify_guard, leaf, untrusted, now, server_name) {
		return error(auth_failed())
	}
}
