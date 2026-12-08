import Bytes, BytesBuilder from "@std/bytes.ms"

export type ParsedIp {
	v6 Bool
	bytes Bytes
}

export type HostPort {
	host, port String
}

type NumResult {
	value, next Int
}

type V4Result {
	bytes List[Int]
	next Int
}

type GroupsResult {
	groups List[Int]
	next Int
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

fn read_number(text Bytes, start, radix, max_digits, limit Int) NumResult? {
	var value = 0
	var count = 0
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

fn read_v4(text Bytes, start Int) V4Result? {
	var at = start
	var out List[Int] = []
	n := text.length()

	for i in 0..4 {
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

fn read_groups(text Bytes, start, limit Int) GroupsResult {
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

fn parse_v6(text Bytes) ParsedIp? {
	n := text.length()
	head := read_groups(text, 0, 8)
	var groups = [0].repeated(8)
	for i in 0..head.groups.length() {
		groups[i] = head.groups[i]
	}

	var at = head.next

	if head.groups.length() < 8 {
		if (
			head.ended_v4
			or at + 1 >= n
			or text.get(at).to_int() != 58
			or text.get(at + 1).to_int() != 58
		) {
			return null
		}

		at += 2

		tail := read_groups(text, at, 8 - (head.groups.length() + 1))
		at = tail.next

		tc := tail.groups.length()
		for i in 0..tc {
			groups[8 - tc + i] = tail.groups[i]
		}
	}

	if at != n { return null }

	var out = BytesBuilder()

	for i in 0..8 {
		out.append((groups[i] / 256).to_uint8() or 0)
		out.append((groups[i] % 256).to_uint8() or 0)
	}

	return ParsedIp(v6: true, bytes: out.build())
}

export fn ip_parse(text Bytes) ParsedIp? {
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

fn is_mapped(b Bytes) Bool {
	for i in 0..10 {
		if b.get(
			i
		).to_int() != 0 { return false }
	}
	return b.get(10).to_int() == 255 and b.get(11).to_int() == 255
}

export fn ip_normalize(ip ParsedIp) ParsedIp {
	if ip.v6 and is_mapped(ip.bytes) {
		return ParsedIp(v6: false, bytes: ip.bytes.view(12, 16).clone())
	}
	return ip.clone()
}

fn hex_char(v Int) UInt8 {
	if v < 10 { return (48 + v).to_uint8() or 0 }
	return (87 + v).to_uint8() or 0
}

fn append_u16_hex(var out BytesBuilder, value Int) Void {
	if value == 0 {
		out.append(48)
		return
	}

	var digits List[UInt8] = []
	var v = value

	while v > 0 {
		digits.append(hex_char(v % 16))
		v /= 16
	}

	var i = digits.length() - 1

	while i >= 0 {
		out.append(digits[i])
		i -= 1
	}
}

fn append_groups_text(var out BytesBuilder, groups List[Int], from, to Int) Void {
	for i in from..to {
		if i > from { out.append(58) }
		append_u16_hex(out, groups[i])
	}
}

export fn ip_text(ip ParsedIp) String {
	b := ip.bytes
	if not ip.v6 {
		return f"{b.get(0)}.{b.get(1)}.{b.get(2)}.{b.get(3)}"
	}
	if is_mapped(b) {
		return f"::ffff:{b.get(12)}.{b.get(13)}.{b.get(14)}.{b.get(15)}"
	}

	groups := [0, 1, 2, 3, 4, 5, 6, 7].map(
		i => b.get(2 * i).to_int() * 256 + b.get(2 * i + 1).to_int()
	)
	var best_at = 0
	var best_len = 0
	var i = 0

	while i < 8 {
		var run = 0
		while i + run < 8 and groups[i + run] == 0 { run += 1 }

		if run > best_len {
			best_at = i
			best_len = run
		}

		i += if run == 0 { 1 } else { run }
	}

	var out = BytesBuilder()

	if best_len < 2 {
		append_groups_text(out, groups, 0, 8)
	} else {
		append_groups_text(out, groups, 0, best_at)
		out.append_bytes("::".view_bytes())
		append_groups_text(out, groups, best_at + best_len, 8)
	}

	return out.drain_string() or ""
}

fn has_bracket(text Bytes) Bool {
	return text.index_of_byte(91) != null or text.index_of_byte(93) != null
}

fn split_bracketed(raw Bytes) HostPort? {
	close := raw.index_of_byte(93)
	if close == null or close < 1 { return null }
	if close + 1 >= raw.length() or raw.get(close + 1).to_int() != 58 {
		return null
	}

	host := raw.view(1, close)
	port := raw.view(close + 2, raw.length())
	if (
		port.index_of_byte(58) != null
		or has_bracket(port)
		or host.index_of_byte(91) != null
	) {
		return null
	}

	return HostPort(host: host.decode_utf8() or "", port: port.decode_utf8() or "")
}

export fn split_host_port(text String) HostPort? {
	raw := text.view_bytes()
	if raw.is_empty() { return null }
	if raw.get(
		0
	).to_int() == 91 { return split_bracketed(raw) }

	var colon = raw.length()
	while colon > 0 and raw.get(
		colon - 1
	).to_int() != 58 { colon -= 1 }
	if colon == 0 { return null }

	host := raw.view(0, colon - 1)
	port := raw.view(colon, raw.length())
	if (host.index_of_byte(58) != null or has_bracket(host) or has_bracket(port)) {
		return null
	}

	return HostPort(host: host.decode_utf8() or "", port: port.decode_utf8() or "")
}

export fn parse_port(text String) Int? {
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

export fn join_host_port(host String, port Int) String {
	if host.view_bytes().index_of_byte(
		58
	) != null { return f"[{host}]:{port}" }
	return f"{host}:{port}"
}
