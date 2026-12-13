import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	hex_value from "@std/internal/text/ascii.ms",
)

export type ParsedIp {
	v6 Bool
	bytes Bytes
}

type ParsedCidr {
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

fn read_number(
	text &Bytes, start UInt, radix Int, max_digits UInt, limit Int
) NumResult? {
	var value = 0
	var count UInt = 0
	var at = start
	n := text.length()

	while at < n {
		d := hex_value(text.get(at).to_int())
		if d < 0 or d >= radix { break }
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
			if at >= n or text.get(at) != b'.' { return null }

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
			if at >= n or text.get(at) != b':' {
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
	return at + 1 < text.length() and text.get(at) == b':' and text.get(at + 1) == b':'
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
		out.append_uint16_be(groups[i].to_uint16_wrapping())
	}
	return ParsedIp(v6: true, bytes: out.build())
}

export fn ip_parse(text &Bytes) ParsedIp? {
	v4 := read_v4(text, 0)

	if v4 != null {
		if v4.next != text.length() { return null }

		var out = BytesBuilder()
		for b in v4.bytes {
			out.append(b.to_uint8_wrapping())
		}
		return ParsedIp(v6: false, bytes: out.build())
	}

	return parse_v6(text)
}

fn is_mapped(b &Bytes) Bool {
	for i in 0..MAPPED_PREFIX {
		if b.get(i) != 0 { return false }
	}
	return b.get(10) == 255 and b.get(11) == 255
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

fn append_groups_text(var out &BytesBuilder, groups &List[Int], from, to UInt) Void {
	for i in from..to {
		if i > from { out.append(b':') }
		out.append_bytes(groups[i].to_hex().view_bytes())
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
	if close + 1 >= raw.length() or raw.get(close + 1) != b':' {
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
	while colon > 0 and raw.get(colon - 1) != b':' { colon -= 1 }
	return colon
}

export fn split_host_port(text &String) HostPort? {
	raw := text.view_bytes()
	if raw.is_empty() { return null }
	if raw.get(0) == b'[' { return split_bracketed(raw) }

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

fn ip_mask(ip &ParsedIp, bits Int) ParsedIp {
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

		out.append(masked.to_uint8_wrapping())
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

export type IpWords {
	hi, lo UInt64
}

export fn ip_pack_u64(raw &Bytes) IpWords {
	var hi UInt64 = 0
	var lo UInt64 = 0
	n := raw.length().to_int() or 0

	for i in 0..n {
		b := raw.get(i.to_uint64() or 0).to_uint64()

		if i < 8 {
			hi = hi | (b << (56 - i * 8))
		} else if i < 16 {
			lo = lo | (b << (56 - (i - 8) * 8))
		}
	}

	return IpWords(hi: hi, lo: lo)
}

fn ip_unpack_u64(v6 Bool, hi, lo UInt64) ParsedIp {
	var out = BytesBuilder()
	count := if v6 { 16 } else { 4 }

	for i in 0..count {
		w := if i < 8 { hi } else { lo }
		shift := 56 - (i % 8) * 8
		out.append(((w >> shift) & 255).to_uint8_wrapping())
	}

	return ParsedIp(v6: v6, bytes: out.build())
}

export fn ip_text_u64(v6 Bool, hi, lo UInt64) String {
	return ip_text(ip_unpack_u64(v6, hi, lo))
}

export fn cidr_text_u64(v6 Bool, prefix UInt8, hi, lo UInt64) String {
	return f"{ip_text(ip_unpack_u64(v6, hi, lo))}/{prefix}"
}

export fn cidr_contains_u64(
	c_v6 Bool, prefix UInt8, c_hi, c_lo UInt64, a_v6 Bool, a_hi, a_lo UInt64
) Bool {
	if c_v6 != a_v6 { return false }
	if prefix == 0 { return true }

	p := prefix.to_int()

	if p <= 64 {
		shift := 64 - p
		return (a_hi >> shift) == (c_hi >> shift)
	}

	shift := 128 - p
	return a_hi == c_hi and (a_lo >> shift) == (c_lo >> shift)
}
