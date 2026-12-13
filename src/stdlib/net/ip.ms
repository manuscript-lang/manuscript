import (
	JsonValue from "@std/data/json.ms",

	cidr_contains_u64, cidr_parse, cidr_text_u64, ip_normalize, ip_pack_u64, ip_parse,
	ip_text_u64 from "@std/internal/net/ip.ms",
	invalid_data from "@std/internal/runtime/errors.ms",
)

// The DNS record categories that `resolve_dns` can request.
export enum DnsKind {
	A  // IPv4 address records for the queried name.
	AAAA  // IPv6 address records for the queried name.
	CNAME  // Canonical name alias records for the queried name.
	MX  // Mail exchange records with priority values.
	NS  // Name server records for the queried zone.
	TXT  // Text records returned as string values.
	PTR  // Reverse address pointer records for an IP.
	SRV  // Service location records with priority, weight and port.
}

// Returns the uppercase wire category.
fn DnsKind.to_string() String {
	return match self {
		A => "A"
		AAAA => "AAAA"
		CNAME => "CNAME"
		MX => "MX"
		NS => "NS"
		TXT => "TXT"
		PTR => "PTR"
		SRV => "SRV"
	}
}

// Numeric address families reported by IP values and host interfaces.
export enum IpFamily {
	IPv4  // A four-byte numeric address.
	IPv6  // A sixteen-byte numeric address.
}

// Returns IPv4 or IPv6.
fn IpFamily.to_string() String {
	return match self {
		IPv4 => "IPv4"
		IPv6 => "IPv6"
	}
}

// A validated numeric IPv4/IPv6 address without a port or zone.
export opaque type IpAddress {
	v6 Bool
	hi, lo UInt64
}

// Returns canonical text; mapped IPv6 input is normalized to IPv4.
fn IpAddress.to_string() String {
	return ip_text_u64(self.v6, self.hi, self.lo)
}

// Writes the canonical text as a JSON string.
fn IpAddress.to_json() JsonValue {
	return JsonValue.StringValue(self.to_string())
}

// Returns the normalized address family.
fn IpAddress.family() IpFamily {
	if self.v6 { return IPv6 }
	return IPv4
}

// A validated, masked numeric CIDR range.
export opaque type Cidr {
	v6 Bool
	prefix UInt8
	hi, lo UInt64
}

// Returns the canonical text of the masked range, such as `10.0.0.0/8`.
fn Cidr.to_string() String {
	return cidr_text_u64(self.v6, self.prefix, self.hi, self.lo)
}

// Writes the canonical text as a JSON string.
fn Cidr.to_json() JsonValue {
	return JsonValue.StringValue(self.to_string())
}

// Reports whether `address` belongs to this CIDR range. The families must match: an
// address written `::ffff:1.2.3.4` is normalized to IPv4, so an IPv4 range contains it
// and a range written in `::ffff:` form (which keeps its IPv6 spelling) contains no
// IPv4 address.
fn Cidr.contains(address &IpAddress) Bool {
	if self.v6 != address.v6 { return false }
	return cidr_contains_u64(self.prefix, self.hi, self.lo, address.hi, address.lo)
}

// DNS record data returned by a typed lookup.
export type DnsRecord {
	// The same typed category used by the query.
	kind DnsKind
	// The record's answer: an IP address for A and AAAA, the target host name for
	// CNAME, MX, NS, PTR, and SRV, or the text for TXT.
	value String
	// The preference of an MX record or the priority of an SRV record, where lower
	// values are tried first; 0 for other kinds.
	priority UInt16
	// The relative weight of an SRV record among targets with the same priority; 0 for
	// other kinds.
	weight UInt16
	// The service port of an SRV record; 0 for other kinds.
	port UInt16
}

// Validates and canonicalizes an IPv4 or IPv6 CIDR range: host bits are cleared, so
// `10.1.2.3/8` is `10.0.0.0/8`, and the prefix length has no sign or leading zero.
export fn parse_cidr(text &String) Cidr! {
	parsed := cidr_parse(text.view_bytes())
	if parsed == null { return error(invalid_data()) }

	words := ip_pack_u64(parsed.addr.bytes)
	return ok(Cidr(
		v6: parsed.addr.v6, prefix: parsed.bits.to_uint8_wrapping(), hi: words.hi,
		lo: words.lo
	))
}

// Validates and canonicalizes an IPv4 or IPv6 address.
export fn parse_ip(text &String) IpAddress! {
	parsed := ip_parse(text.view_bytes())
	if parsed == null { return error(invalid_data()) }

	norm := ip_normalize(parsed)
	words := ip_pack_u64(norm.bytes)
	return ok(IpAddress(v6: norm.v6, hi: words.hi, lo: words.lo))
}
