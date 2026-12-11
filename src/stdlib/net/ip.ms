// ms: allow_effect ffi

import (
	JsonValue from "@std/data/json.ms",

	msstd_net_cidr_new, msstd_net_ip_new from "@std/internal/abi/net.ms",
	cidr_contains,
	cidr_parse,
	cidr_text,
	ip_normalize,
	ip_parse,
	ip_text,
	pack_addr_bytes,
	unpack_cidr,
	unpack_ip from "@std/internal/net/ip.ms",
	net_cidr_bytes, net_ip_bytes from "@std/internal/net/net.ms",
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
	match self {
		A => return "A"
		AAAA => return "AAAA"
		CNAME => return "CNAME"
		MX => return "MX"
		NS => return "NS"
		TXT => return "TXT"
		PTR => return "PTR"
		SRV => return "SRV"
	}
}

// Numeric address families reported by IP values and host interfaces.
export enum IpFamily {
	IPv4  // A four-byte numeric address.
	IPv6  // A sixteen-byte numeric address.
}

// Returns IPv4 or IPv6.
fn IpFamily.to_string() String {
	match self {
		IPv4 => return "IPv4"
		IPv6 => return "IPv6"
	}
}

// A validated numeric IPv4/IPv6 address without a port or zone.
export extern type IpAddress

// Returns canonical text; mapped IPv6 input is normalized to IPv4.
fn IpAddress.to_string() String {
	return ip_text(unpack_ip(net_ip_bytes(self)))
}

// Writes the canonical text as a JSON string.
fn IpAddress.to_json() JsonValue {
	return JsonValue.StringValue(self.to_string())
}

// Returns the normalized address family.
fn IpAddress.family() IpFamily {
	if unpack_ip(net_ip_bytes(self)).v6 { return IPv6 }
	return IPv4
}

// A validated, masked numeric CIDR range.
export extern type Cidr

// Returns the canonical text of the masked range, such as `10.0.0.0/8`.
fn Cidr.to_string() String {
	return cidr_text(unpack_cidr(net_cidr_bytes(self)))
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
	cidr := unpack_cidr(net_cidr_bytes(self))
	ip := unpack_ip(net_ip_bytes(address))
	return cidr_contains(cidr, ip)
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

	return ok(msstd_net_cidr_new(
		pack_addr_bytes(parsed.addr.v6, parsed.bits, parsed.addr.bytes)
	))
}

// Validates and canonicalizes an IPv4 or IPv6 address.
export fn parse_ip(text &String) IpAddress! {
	parsed := ip_parse(text.view_bytes())
	if parsed == null { return error(invalid_data()) }

	norm := ip_normalize(parsed)
	return ok(msstd_net_ip_new(pack_addr_bytes(norm.v6, 0, norm.bytes)))
}
