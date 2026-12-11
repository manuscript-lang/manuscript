// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CFn, CInt, CSize, ConstPtr, Ptr, bytes_ptr, c_fn from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_csize from "@std/internal/c/int.ms",
	hex_lower_char from "@std/internal/text/ascii.ms",
)

// ms: allow MSL143 memcpy copies memory of any C type
extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn msstd_net_codecs_ready() CInt

extern fn msstd_net_set_ip_codecs(
	pi,
	pc CFn[fn(ConstPtr[UInt8]?, Int64, Ptr[UInt8]) CInt],
	ti,
	tc CFn[fn(ConstPtr[UInt8], Ptr[UInt8]) CInt],
) Void

export type ParsedIp {
	v6 Bool
	bytes Bytes
}

export type ParsedCidr {
	addr ParsedIp
	bits Int
}

export type HostPort {
	host, port String
}

type NumResult {
	value Int
	next UInt
}

type V4Result {
	bytes List[Int]
	next UInt
}

type GroupsResult {
	groups List[Int]
	next UInt
	ended_v4 Bool
}

fn digit_value(byte, radix Int) Int {
	var v = -1

	if byte >= 48 and byte <= 57 {
		v = byte - 48
	} else if byte >= 97 and byte <= 102 {
		v = byte - 97 + 10
	} else if byte >= 65 and byte <= 70 {
		v = byte - 65 + 10
	}

	if v >= 0 and v < radix { return v }

	return -1
}

fn read_number(
	text &Bytes, start UInt, radix Int, max_digits UInt, limit Int
) NumResult? {
	var value = 0
	var count UInt = 0
	var at = start
	n := text.length()

	while at < n {
		d := digit_value(text.get(at).to_int(), radix)
		if d < 0 { break }
		if count == max_digits or (radix == 10 and count == 1 and value == 0) {
			return null
		}

		value = value * radix + d
		count += 1
		at += 1
	}

	if count == 0 or value > limit { return null }

	return NumResult(value: value, next: at)
}

fn read_v4(text &Bytes, start UInt) V4Result? {
	var at = start
	var out List[Int] = []
	n := text.length()

	for i in 0..OCTETS {
		if i > 0 {
			if at >= n or text.get(at).to_int() != 46 { return null }

			at += 1
		}

		num := read_number(text, at, 10, 3, 255)
		if num == null { return null }

		out.append(num.value)
		at = num.next
	}

	return V4Result(bytes: out, next: at)
}

fn read_groups(text &Bytes, start, limit UInt) GroupsResult {
	var groups List[Int] = []
	var at = start
	n := text.length()

	for i in 0..limit {
		saved := at

		if i > 0 {
			if at >= n or text.get(at).to_int() != 58 {
				return GroupsResult(groups: groups, next: at, ended_v4: false)
			}

			at += 1
		}

		if i + 1 < limit {
			v4 := read_v4(text, at)

			if v4 != null {
				groups.append(v4.bytes[0] * 256 + v4.bytes[1])
				groups.append(v4.bytes[2] * 256 + v4.bytes[3])
				return GroupsResult(groups: groups, next: v4.next, ended_v4: true)
			}
		}

		g := read_number(text, at, 16, 4, 0xffff)
		if g == null {
			return GroupsResult(groups: groups, next: saved, ended_v4: false)
		}

		groups.append(g.value)
		at = g.next
	}

	return GroupsResult(groups: groups, next: at, ended_v4: false)
}

// Whether the bytes at `at` are `::`.
fn is_double_colon(text &Bytes, at UInt) Bool {
	return (
		at + 1 < text.length() and text.get(at).to_int() == 58
		and text.get(at + 1).to_int() == 58
	)
}

fn parse_v6(text &Bytes) ParsedIp? {
	n := text.length()
	head := read_groups(text, 0, GROUPS)
	var groups = [0].repeated(GROUPS)
	for i in 0..head.groups.length() {
		groups[i] = head.groups[i]
	}

	var at = head.next

	if head.groups.length() < 8 {
		if head.ended_v4 or not is_double_colon(text, at) { return null }

		at += 2

		tail := read_groups(text, at, GROUPS - (head.groups.length() + 1))
		at = tail.next

		tc := tail.groups.length()
		for i in 0..tc {
			groups[GROUPS - tc + i] = tail.groups[i]
		}
	}

	if at != n { return null }

	var out = BytesBuilder()
	for i in 0..GROUPS {
		out.append_uint16_be(groups[i].to_uint16() or 0)
	}
	return ParsedIp(v6: true, bytes: out.build())
}

export fn ip_parse(text &Bytes) ParsedIp? {
	v4 := read_v4(text, 0)

	if v4 != null {
		if v4.next != text.length() { return null }

		var out = BytesBuilder()
		for b in v4.bytes {
			out.append(b.to_uint8() or 0)
		}
		return ParsedIp(v6: false, bytes: out.build())
	}

	return parse_v6(text)
}

fn is_mapped(b &Bytes) Bool {
	for i in 0..MAPPED_PREFIX {
		if b.get(i).to_int() != 0 { return false }
	}
	return b.get(10).to_int() == 255 and b.get(11).to_int() == 255
}

export fn ip_normalize(ip &ParsedIp) ParsedIp {
	if ip.v6 and is_mapped(ip.bytes) {
		return ParsedIp(v6: false, bytes: ip.bytes.view(12, 16).clone())
	}
	return ip.clone()
}

GROUPS UInt := 8
OCTETS UInt := 4
MAPPED_PREFIX UInt := 10

fn append_u16_hex(var out &BytesBuilder, value Int) Void {
	if value == 0 {
		out.append(48)
		return
	}

	var digits List[UInt8] = []
	var v = value

	while v > 0 {
		digits.append(hex_lower_char(v % 16))
		v /= 16
	}

	var i = digits.length()

	while i > 0 {
		i -= 1
		out.append(digits[i])
	}
}

fn append_groups_text(var out &BytesBuilder, groups &List[Int], from, to UInt) Void {
	for i in from..to {
		if i > from { out.append(58) }
		append_u16_hex(out, groups[i])
	}
}

export fn ip_text(ip &ParsedIp) String {
	b := ip.bytes
	if not ip.v6 {
		return f"{b.get(0)}.{b.get(1)}.{b.get(2)}.{b.get(3)}"
	}
	if is_mapped(b) {
		return f"::ffff:{b.get(12)}.{b.get(13)}.{b.get(14)}.{b.get(15)}"
	}

	groups := (0..GROUPS).map(i => b.uint16_be(2 * i).get_or(0).to_int())
	var best_at UInt = 0
	var best_len UInt = 0
	var i UInt = 0

	while i < GROUPS {
		var run UInt = 0
		while i + run < GROUPS and groups[i + run] == 0 { run += 1 }

		if run > best_len {
			best_at = i
			best_len = run
		}

		if run == 0 { i += 1 } else { i += run }
	}

	var out = BytesBuilder()

	if best_len < 2 {
		append_groups_text(out, groups, 0, GROUPS)
	} else {
		append_groups_text(out, groups, 0, best_at)
		out.append_bytes("::".view_bytes())
		append_groups_text(out, groups, best_at + best_len, GROUPS)
	}

	return out.drain().decode_utf8() or ""
}

fn has_bracket(text &Bytes) Bool {
	return text.index_of_byte(91) != null or text.index_of_byte(93) != null
}

fn split_bracketed(raw &Bytes) HostPort? {
	close := raw.index_of_byte(93)
	if close == null or close < 1 { return null }
	if close + 1 >= raw.length() or raw.get(close + 1).to_int() != 58 {
		return null
	}

	host := raw.view(1, close)
	port := raw.view(close + 2, raw.length())
	if (
		port.index_of_byte(58) != null or has_bracket(port)
		or host.index_of_byte(91) != null
	) {
		return null
	}

	return HostPort(host: host.decode_utf8() or "", port: port.decode_utf8() or "")
}

// The index after the last `:` of `raw`, or 0 when it has none.
fn after_last_colon(raw &Bytes) UInt {
	var colon = raw.length()
	while colon > 0 and raw.get(colon - 1).to_int() != 58 { colon -= 1 }
	return colon
}

export fn split_host_port(text &String) HostPort? {
	raw := text.view_bytes()
	if raw.is_empty() { return null }
	if raw.get(0).to_int() == 91 { return split_bracketed(raw) }

	colon := after_last_colon(raw)
	if colon == 0 { return null }

	host := raw.view(0, colon - 1)
	port := raw.view(colon, raw.length())
	if host.index_of_byte(58) != null or has_bracket(host) or has_bracket(port) {
		return null
	}

	return HostPort(host: host.decode_utf8() or "", port: port.decode_utf8() or "")
}

export fn parse_port(text &String) Int? {
	raw := text.view_bytes()
	n := raw.length()
	if n == 0 or n > 5 { return null }

	var value = 0

	for i in 0..n {
		b := raw.get(i).to_int()
		if b < 48 or b > 57 { return null }

		value = value * 10 + (b - 48)
	}

	if value > 65535 { return null }

	return value
}

export fn join_host_port(host &String, port Int) String {
	if host.view_bytes().index_of_byte(58) != null { return f"[{host}]:{port}" }
	return f"{host}:{port}"
}

export fn ip_mask(ip &ParsedIp, bits Int) ParsedIp {
	var size UInt = 4
	if ip.v6 { size = 16 }

	var out = BytesBuilder()

	for i in 0..size {
		start_bit := (8 * i).to_int() or 0
		var keep = 0

		if bits >= start_bit + 8 {
			keep = 8
		} else if bits > start_bit {
			keep = bits - start_bit
		}

		orig := ip.bytes.get(i).to_int()
		var masked = 0

		if keep == 8 {
			masked = orig
		} else if keep > 0 {
			var step = 1
			for bit_idx in 0..(8 - keep) { step *= 2 }
			masked = orig - (orig % step)
		}

		out.append(masked.to_uint8() or 0)
	}

	return ParsedIp(v6: ip.v6, bytes: out.build())
}

export fn cidr_parse(text &Bytes) ParsedCidr? {
	slash := text.index_of_byte(47)
	if slash == null { return null }

	addr_view := text.view(0, slash)
	bits_view := text.view(slash + 1, text.length())
	bits_num := read_number(bits_view, 0, 10, 3, 128)
	if bits_num == null or bits_num.next != bits_view.length() { return null }

	ip := ip_parse(addr_view)
	if ip == null { return null }

	limit := if ip.v6 { 128 } else { 32 }
	if bits_num.value > limit { return null }

	return ParsedCidr(addr: ip_mask(ip, bits_num.value), bits: bits_num.value)
}

export fn cidr_text(cidr &ParsedCidr) String {
	return f"{ip_text(cidr.addr)}/{cidr.bits}"
}

export fn cidr_contains(cidr &ParsedCidr, ip &ParsedIp) Bool {
	if cidr.addr.v6 != ip.v6 { return false }

	masked := ip_mask(ip, cidr.bits)
	return masked.bytes == cidr.addr.bytes
}

export fn fold_host(host &String) String {
	raw := host.view_bytes()
	var len = raw.length()
	if len > 0 and raw.get(len - 1).to_int() == 46 { len -= 1 }

	var out = BytesBuilder()

	for i in 0..len {
		b := raw.get(i).to_int()
		lo := if b >= 65 and b <= 90 { b + 32 } else { b }
		out.append(lo.to_uint8() or 0)
	}

	return out.drain().decode_utf8() or ""
}

export fn pad_ip16(ip &ParsedIp) Bytes {
	var out = BytesBuilder()
	out.append_bytes(ip.bytes)
	while out.length() < 16 { out.append(0) }
	return out.build()
}

export fn pack_addr_bytes(v6 Bool, bits Int, ip_bytes &Bytes) Bytes {
	var out = BytesBuilder()
	out.append((if v6 { 1 } else { 0 }).to_uint8() or 0)
	out.append(bits.to_uint8() or 0)

	n := if ip_bytes.length() < 16 { ip_bytes.length() } else { 16 }
	if n > 0 {
		out.append_bytes(ip_bytes.view(0, n))
	}
	while out.length() < 18 { out.append(0) }
	return out.build()
}

export fn unpack_ip(raw &Bytes) ParsedIp {
	v6 := raw.get(0).to_int() != 0
	var end UInt = 6
	if v6 { end = 18 }
	return ParsedIp(v6: v6, bytes: raw.view(2, end).clone())
}

export fn unpack_cidr(raw &Bytes) ParsedCidr {
	v6 := raw.get(0).to_int() != 0
	bits := raw.get(1).to_int()
	var end UInt = 6
	if v6 { end = 18 }
	return ParsedCidr(
		addr: ParsedIp(v6: v6, bytes: raw.view(2, end).clone()), bits: bits
	)
}

fn cb_parse_ip(ptr ConstPtr[UInt8]?, len Int64, out18 Ptr[UInt8]) CInt {
	n := len.to_int().to_uint64() or 0
	if ptr == null or n == 0 or n > 64 { return 0 }

	parsed := ip_parse(msrt_bytes_from_ptr(ptr, n))
	if parsed == null { return 0 }

	norm := ip_normalize(parsed)
	packed := pack_addr_bytes(norm.v6, 0, norm.bytes)
	void memcpy(out18, bytes_ptr(packed), to_csize(18))
	return 1
}

fn cb_parse_cidr(ptr ConstPtr[UInt8]?, len Int64, out18 Ptr[UInt8]) CInt {
	n := len.to_int().to_uint64() or 0
	if ptr == null or n == 0 or n > 64 { return 0 }

	parsed := cidr_parse(msrt_bytes_from_ptr(ptr, n))
	if parsed == null { return 0 }

	packed := pack_addr_bytes(parsed.addr.v6, parsed.bits, parsed.addr.bytes)
	void memcpy(out18, bytes_ptr(packed), to_csize(18))
	return 1
}

fn cb_text_ip(raw18 ConstPtr[UInt8], out64 Ptr[UInt8]) CInt {
	tb := ip_text(unpack_ip(msrt_bytes_from_ptr(raw18, 18))).view_bytes()
	n := tb.length()
	if n == 0 or n > 64 { return 0 }

	void memcpy(out64, bytes_ptr(tb), to_csize(n))
	return (n.to_int() or 0).to_int32() or 0
}

fn cb_text_cidr(raw18 ConstPtr[UInt8], out64 Ptr[UInt8]) CInt {
	tb := cidr_text(unpack_cidr(msrt_bytes_from_ptr(raw18, 18))).view_bytes()
	n := tb.length()
	if n == 0 or n > 64 { return 0 }

	void memcpy(out64, bytes_ptr(tb), to_csize(n))
	return (n.to_int() or 0).to_int32() or 0
}

export fn net_ip_register_codecs() Void {
	if msstd_net_codecs_ready() != 0 { return }

	msstd_net_set_ip_codecs(
		c_fn(cb_parse_ip), c_fn(cb_parse_cidr), c_fn(cb_text_ip), c_fn(cb_text_cidr)
	)
}
