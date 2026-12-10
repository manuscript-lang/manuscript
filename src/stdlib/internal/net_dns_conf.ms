import (
	Bytes from "@std/bytes.ms",

	ip_parse, join_host_port from "@std/internal/net_ip.ms",
)

export type DnsConfig {
	servers, search List[String]
	ndots UInt
}

fn is_blank(b Int) Bool {
	return b == 32 or b == 9 or b == 13
}

type WordResult {
	word Bytes
	next UInt
}

fn next_word(line &Bytes, start UInt) WordResult? {
	var at UInt = start
	n := line.length()
	while at < n and is_blank(line.get(at).to_int()) { at += 1 }
	if at >= n { return null }

	wstart := at
	while at < n and not is_blank(line.get(at).to_int()) { at += 1 }
	return WordResult(word: line.view(wstart, at).clone(), next: at)
}

fn add_server(var servers &List[String], address &Bytes) Void {
	var zone UInt = 0
	n := address.length()
	while zone < n and address.get(zone).to_int() != 37 { zone += 1 }

	host := address.view(0, zone)
	if ip_parse(host) == null { return }

	host_str := host.decode_utf8() or ""
	servers.append(join_host_port(host_str, 53))
}

// Parses the digits after `ndots:`, capped like the system resolver.
fn ndots_value(word &Bytes, from UInt) UInt {
	var value UInt = 0
	var i UInt = from

	while i < word.length() and value < 15 {
		b := word.get(i).to_uint64()
		if b < 48 or b > 57 { break }

		value = value * 10 + (b - 48)
		i += 1
	}

	return value
}

fn read_options_ndots(line &Bytes, start, cur_ndots UInt) UInt {
	var ndots = cur_ndots
	var at UInt = start
	prefix := "ndots:".view_bytes()

	while true {
		w := next_word(line, at)
		if w == null { break }

		at = w.next

		word := w.word
		if word.length() > prefix.length() and word.view(0, prefix.length()) == prefix {
			ndots = ndots_value(word, prefix.length())
		}
	}

	return ndots
}

fn search_domain_length(word &Bytes) UInt {
	n := word.length()
	if n > 0 and word.get(n - 1).to_int() == 46 { return n - 1 }

	return n
}

fn read_search(line &Bytes, start UInt) List[String] {
	var search List[String] = []
	var at UInt = start

	while true {
		w := next_word(line, at)
		if w == null { break }

		at = w.next

		word := w.word
		len := search_domain_length(word)
		if len > 0 {
			search.append(word.view(0, len).clone().decode_utf8() or "")
		}
	}

	return search
}

fn apply_line(var config &DnsConfig, line &Bytes) Void {
	k := next_word(line, 0)
	if k == null { return }

	key := k.word

	if key == "nameserver".view_bytes() {
		w := next_word(line, k.next)
		if w != null { add_server(config.servers, w.word) }
	} else if key == "search".view_bytes() or key == "domain".view_bytes() {
		config.search = read_search(line, k.next)
	} else if key == "options".view_bytes() {
		config.ndots = read_options_ndots(line, k.next, config.ndots)
	}
}

fn line_end(text &Bytes, start UInt) UInt {
	var at UInt = start
	n := text.length()
	while at < n and text.get(at).to_int() != 10 { at += 1 }
	return at
}

export fn parse_resolv_conf(text &Bytes) DnsConfig {
	var config = DnsConfig(servers: [], search: [], ndots: 1)
	n := text.length()
	var line_start UInt = 0

	while line_start < n {
		end := line_end(text, line_start)
		apply_line(config, text.view(line_start, end))
		line_start = end + 1
	}

	return config
}
