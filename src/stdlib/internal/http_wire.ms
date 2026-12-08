import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
)

SNIFF_LEN := 512
MP4_BRAND List[UInt8] := [109, 112, 52]
PNG_SIG List[UInt8] := [137, 80, 78, 71, 13, 10, 26, 10]
JPEG_SIG List[UInt8] := [255, 216, 255]
ICO_SIG List[UInt8] := [0, 0, 1, 0]
OGG_SIG List[UInt8] := [79, 103, 103, 83, 0]
MIDI_SIG List[UInt8] := [77, 84, 104, 100, 0, 0, 0, 6]
TTF_SIG List[UInt8] := [0, 1, 0, 0]
RAR_SIG List[UInt8] := [82, 97, 114, 33, 26, 7, 0]
ZIP_SIG List[UInt8] := [80, 75, 3, 4]
GZIP_SIG List[UInt8] := [31, 139, 8]
AUTHORITY_OK List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 0, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0
]
SNIFF_PREFIX List[UInt8] := [
	1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 1, 1
]

export type HttpTargetResult {
	ok, has_host Bool
	path, query, host, reason String
}

fn u8(data Bytes, i Int) Int {
	return data[i].to_int()
}

fn to_u8(v Int) UInt8 {
	return v.to_uint8() or 0
}

fn eq_lit_ci(hold data Bytes, off, end UInt, lit String) Bool {
	lb := lit.view_bytes()
	ln := lb.length()
	if off < 0 or end > data.length() or off + ln > end { return false }

	var i UInt = 0

	while i < ln {
		var a = data[off + i].to_int()
		var b = lb[i].to_int()
		if a >= 65 and a <= 90 { a += 32 }
		if b >= 65 and b <= 90 { b += 32 }
		if a != b { return false }

		i += 1
	}

	return true
}

fn eq_lit_exact(hold data Bytes, off, end UInt, hold lit List[UInt8]) Bool {
	ln := lit.length()
	if off < 0 or end > data.length() or off + ln > end { return false }

	var i UInt = 0

	while i < ln {
		if data[off + i] != lit[i] { return false }

		i += 1
	}

	return true
}

fn eq_str_exact(hold data Bytes, off, end UInt, lit String) Bool {
	lb := lit.view_bytes()
	ln := lb.length()
	if off < 0 or end > data.length() or off + ln > end { return false }

	var i UInt = 0

	while i < ln {
		if data[off + i] != lb[i] { return false }

		i += 1
	}

	return true
}

fn is_ws_sniff(b Int) Bool {
	return b == 9 or b == 10 or b == 12 or b == 13 or b == 32
}

fn is_tag_end(b Int) Bool {
	return b == 62 or is_ws_sniff(b)
}

fn is_html_tag(hold data Bytes, off UInt, end UInt, tag String) Bool {
	if not eq_lit_ci(data, off, end, tag) { return false }

	tag_end := off + tag.view_bytes().length()
	if tag_end < 0 or tag_end >= end or end > data.length() { return false }

	return is_tag_end(data[tag_end].to_int())
}

fn is_mp4(hold data Bytes, len UInt) Bool {
	if len < 12 or len > data.length() { return false }

	size UInt := (
		(data[0].to_int() * 16777216)
		+ (data[1].to_int() * 65536)
		+ (data[2].to_int() * 256)
		+ data[3].to_int()
	)
	if size < 12 or size > len or (size % 4) != 0 { return false }
	if not eq_str_exact(data, 4, len, "ftyp") { return false }
	if eq_lit_exact(data, 8, len, MP4_BRAND) { return true }

	var i UInt = 16

	while i + 3 <= size {
		if eq_lit_exact(data, i, len, MP4_BRAND) { return true }

		i += 4
	}

	return false
}

fn match_html_or_xml(hold data Bytes, len UInt) Int {
	if len > data.length() { return -1 }

	var i UInt = 0
	while i < len and is_ws_sniff(data[i].to_int()) {
		i += 1
	}
	if i >= len or data[i] != 60 { return -1 }
	if eq_str_exact(data, i, len, "<?xml") { return 2 }
	if eq_str_exact(data, i, len, "<!--") { return 3 }
	if is_html_tag(data, i, len, "<!DOCTYPE HTML") { return 3 }
	if is_html_tag(data, i, len, "<HTML") { return 3 }
	if is_html_tag(data, i, len, "<HEAD") { return 3 }
	if is_html_tag(data, i, len, "<SCRIPT") { return 3 }
	if is_html_tag(data, i, len, "<IFRAME") { return 3 }
	if is_html_tag(data, i, len, "<H1") { return 3 }
	if is_html_tag(data, i, len, "<DIV") { return 3 }
	if is_html_tag(data, i, len, "<FONT") { return 3 }
	if is_html_tag(data, i, len, "<TABLE") { return 3 }
	if is_html_tag(data, i, len, "<A") { return 3 }
	if is_html_tag(data, i, len, "<STYLE") { return 3 }
	if is_html_tag(data, i, len, "<TITLE") { return 3 }
	if is_html_tag(data, i, len, "<B") { return 3 }
	if is_html_tag(data, i, len, "<BODY") { return 3 }
	if is_html_tag(data, i, len, "<BR") { return 3 }
	if is_html_tag(data, i, len, "<P") { return 3 }

	return -1
}

export fn http_detect_content_type_code(hold data Bytes) Int {
	total := data.length()
	len UInt := if total > SNIFF_LEN { SNIFF_LEN } else { total }
	if len <= 0 { return 0 }

	b0 := data[0].to_int()

	if SNIFF_PREFIX[b0] != 0 {
		if len >= 2 {
			b1 := data[1].to_int()
			if b0 == 254 and b1 == 255 { return 0 }
			if b0 == 255 and b1 == 254 { return 0 }
		}

		if len >= 3 and b0 == 239 and data[1] == 187 and data[2] == 191 {
			return 0
		}

		html := match_html_or_xml(data, len)
		if html >= 0 { return html }
		if eq_str_exact(data, 0, len, "%PDF-") { return 4 }
		if eq_str_exact(data, 0, len, "%!PS-Adobe-") { return 5 }
		if (
			eq_str_exact(data, 0, len, "GIF87a")
			or eq_str_exact(data, 0, len, "GIF89a")
		) {
			return 6
		}
		if eq_lit_exact(data, 0, len, PNG_SIG) { return 7 }
		if eq_lit_exact(data, 0, len, JPEG_SIG) { return 8 }
		if eq_str_exact(data, 0, len, "BM") { return 9 }
		if eq_lit_exact(data, 0, len, ICO_SIG) { return 10 }

		if len >= 12 and eq_str_exact(data, 0, len, "RIFF") {
			if eq_str_exact(data, 8, len, "WEBP") { return 11 }
			if eq_str_exact(data, 8, len, "WAVE") { return 12 }
			if eq_str_exact(data, 8, len, "AVI ") { return 13 }
		}

		if (
			len >= 12
			and eq_str_exact(data, 0, len, "FORM")
			and eq_str_exact(data, 8, len, "AIFF")
		) {
			return 14
		}
		if eq_str_exact(data, 0, len, ".snd") { return 15 }
		if eq_lit_exact(data, 0, len, OGG_SIG) { return 16 }
		if eq_lit_exact(data, 0, len, MIDI_SIG) { return 17 }
		if eq_str_exact(data, 0, len, "ID3") { return 18 }
		if eq_str_exact(data, 0, len, "fLaC") { return 19 }
		if eq_str_exact(data, 0, len, "wOFF") { return 20 }
		if eq_str_exact(data, 0, len, "wOF2") { return 21 }
		if eq_lit_exact(data, 0, len, TTF_SIG) { return 22 }
		if eq_str_exact(data, 0, len, "OTTO") { return 23 }
		if eq_str_exact(data, 0, len, "ttcf") { return 24 }
		if eq_lit_exact(data, 0, len, RAR_SIG) { return 26 }
		if eq_lit_exact(data, 0, len, ZIP_SIG) { return 27 }
		if eq_lit_exact(data, 0, len, GZIP_SIG) { return 28 }
		if is_mp4(data, len) { return 29 }
	}

	if len >= 36 and data[34] == 76 and data[35] == 80 { return 25 }

	if total <= SNIFF_LEN {
		var i UInt = 0

		while i + 4 <= total {
			if (
				data[i] >= 32
				and data[i + 1] >= 32
				and data[i + 2] >= 32
				and data[i + 3] >= 32
			) {
				i += 4
				continue
			}

			break
		}

		while i < total {
			b := data[i].to_int()
			if b < 32 and b != 9 and b != 10 and b != 12 and b != 13 and b != 27 {
				return 1
			}

			i += 1
		}

		return 0
	}

	var i UInt = 0

	while i < total and i < SNIFF_LEN {
		b := data[i].to_int()
		if b < 32 and b != 9 and b != 10 and b != 12 and b != 13 and b != 27 {
			return 1
		}

		i += 1
	}

	return 0
}

export fn http_content_type_str(code Int) String {
	if code == 0 { return "text/plain; charset=utf-8" }
	if code == 1 { return "application/octet-stream" }
	if code == 2 { return "text/xml; charset=utf-8" }
	if code == 3 { return "text/html; charset=utf-8" }
	if code == 4 { return "application/pdf" }
	if code == 5 { return "application/postscript" }
	if code == 6 { return "image/gif" }
	if code == 7 { return "image/png" }
	if code == 8 { return "image/jpeg" }
	if code == 9 { return "image/bmp" }
	if code == 10 { return "image/x-icon" }
	if code == 11 { return "image/webp" }
	if code == 12 { return "audio/wave" }
	if code == 13 { return "video/avi" }
	if code == 14 { return "audio/aiff" }
	if code == 15 { return "audio/basic" }
	if code == 16 { return "application/ogg" }
	if code == 17 { return "audio/midi" }
	if code == 18 { return "audio/mpeg" }
	if code == 19 { return "audio/flac" }
	if code == 20 { return "font/woff" }
	if code == 21 { return "font/woff2" }
	if code == 22 { return "font/ttf" }
	if code == 23 { return "font/otf" }
	if code == 24 { return "font/collection" }
	if code == 25 { return "application/vnd.ms-fontobject" }
	if code == 26 { return "application/x-rar-compressed" }
	if code == 27 { return "application/zip" }
	if code == 28 { return "application/x-gzip" }
	if code == 29 { return "video/mp4" }

	return "application/octet-stream"
}

export fn http_detect_content_type(data Bytes) String {
	return http_content_type_str(http_detect_content_type_code(data))
}

fn valid_port_digits_bytes(hold data Bytes, start, end UInt) Bool {
	if start < 0 or start >= end or end > data.length() { return false }

	var i = start

	while i < end {
		b := data[i].to_int()
		if b < 48 or b > 57 { return false }

		i += 1
	}

	return true
}

export fn http_valid_authority(hold data Bytes, off, len UInt) Bool {
	if len <= 0 or off < 0 or off + len > data.length() { return false }

	end := off + len

	if data[off] == 91 {
		var close = -1
		var i = off + 1

		while i < end {
			b := data[i].to_int()

			if b == 93 {
				close = i
				break
			}

			if b <= 32 or b >= 127 or b == 91 { return false }

			i += 1
		}

		if close <= off + 1 { return false }
		if close + 1 == end { return true }
		if data[close + 1] != 58 { return false }

		return valid_port_digits_bytes(data, close + 2, end)
	}

	var colon = -1
	var i = off

	while i < end {
		b := data[i].to_int()

		if b == 58 {
			if colon >= 0 { return false }

			colon = i
		} else if AUTHORITY_OK[b] == 0 {
			return false
		}

		i += 1
	}

	if colon == off { return false }
	if colon > 0 { return valid_port_digits_bytes(data, colon + 1, end) }

	return true
}

fn hex_val(b Int) Int {
	if b >= 48 and b <= 57 { return b - 48 }
	if b >= 65 and b <= 70 { return b - 55 }
	if b >= 97 and b <= 102 { return b - 87 }

	return -1
}

fn is_plain_clean_path(hold data Bytes, off, len UInt) Bool {
	if len <= 0 or off < 0 or off + len > data.length() { return false }
	if data[off] != 47 { return false }

	var start = off + 1
	end := off + len
	var i = off + 1

	while i <= end {
		b := if i < end { data[i].to_int() } else { 47 }
		if i < end and b == 37 { return false }

		if i < end and b != 47 {
			i += 1
			continue
		}

		seg_len := i - start
		last := i == end
		if seg_len == 0 and not (last and i > off + 1) {
			return i == off + 1 and last
		}
		if seg_len == 1 and start < end and data[start] == 46 { return false }
		if (
			seg_len == 2
			and start + 1 < end
			and data[start] == 46
			and data[start + 1] == 46
		) {
			return false
		}

		start = i + 1
		i += 1
	}

	return true
}

fn clean_posix_path(raw Bytes) String {
	len := raw.length()
	if len == 0 { return "/" }

	rooted := u8(raw, 0) == 47
	trailing := len > 0 and u8(raw, len - 1) == 47
	var starts List[Int] = []
	var ends List[Int] = []
	var i UInt = 0

	while i < len {
		while i < len and u8(raw, i) == 47 {
			i += 1
		}
		if i >= len { break }

		seg_start := i
		while i < len and u8(raw, i) != 47 {
			i += 1
		}

		seg_len := i - seg_start
		if seg_len == 1 and u8(raw, seg_start) == 46 { continue }

		if (seg_len == 2 and u8(raw, seg_start) == 46 and u8(raw, seg_start + 1) == 46) {
			if not starts.is_empty() {
				last_start := starts[starts.length() - 1]
				last_end := ends[ends.length() - 1]

				if not (
					last_end - last_start == 2
					and u8(raw, last_start) == 46
					and u8(raw, last_start + 1) == 46
				) {
					void starts.pop()
					void ends.pop()
					continue
				}
			}

			if not rooted {
				starts.append(seg_start)
				ends.append(i)
			}

			continue
		}

		starts.append(seg_start)
		ends.append(i)
	}

	var out = BytesBuilder()
	if rooted { out.append(47) }

	var k UInt = 0
	sc := starts.length()

	while k < sc {
		if k > 0 { out.append(47) }
		out.append_bytes(raw.view(starts[k], ends[k]))
		k += 1
	}

	if not rooted and sc == 0 { out.append(46) }
	if trailing and not (out.length() == 1 and out.get(0).to_int() == 47) {
		out.append(47)
	}
	if out.length() == 0 { return "/" }

	return out.drain_string() or "/"
}

fn bad_target(move reason String) HttpTargetResult {
	return HttpTargetResult(
		ok: false,
		has_host: false,
		path: "",
		query: "",
		host: "",
		reason: reason,
	)
}

fn finish_path_query(
	data Bytes,
	path_off,
	path_len,
	q_off,
	q_len UInt,
	has_host Bool,
	move host String,
) HttpTargetResult {
	var query = ""

	if q_len > 0 {
		qtext := data.decode_utf8_range(q_off, q_off + q_len)
		if qtext == null { return bad_target("invalid UTF-8 URL") }

		query = qtext
	}

	if path_len == 1 and u8(data, path_off) == 42 {
		return HttpTargetResult(
			ok: true,
			has_host: has_host,
			path: "*",
			query: query,
			host: host,
			reason: "",
		)
	}

	if is_plain_clean_path(data, path_off, path_len) {
		ptext := data.decode_utf8_range(path_off, path_off + path_len)
		if ptext == null { return bad_target("invalid UTF-8 URL") }

		return HttpTargetResult(
			ok: true,
			has_host: has_host,
			path: ptext,
			query: query,
			host: host,
			reason: "",
		)
	}

	var decoded = BytesBuilder()
	decoded.reserve(path_len)

	var i UInt = 0
	var bad_escape = false

	while i < path_len {
		b := u8(data, path_off + i)

		if b == 37 {
			if i + 2 >= path_len { return bad_target("invalid percent-encoding") }

			h1 := hex_val(u8(data, path_off + i + 1))
			h2 := hex_val(u8(data, path_off + i + 2))
			if h1 < 0 or h2 < 0 { return bad_target("invalid percent-encoding") }

			dv := (h1 * 16) + h2
			if dv == 0 or dv == 47 { bad_escape = true }
			decoded.append(to_u8(dv))
			i += 3
			continue
		}

		if b == 0 { bad_escape = true }
		decoded.append(to_u8(b))
		i += 1
	}

	raw_dec := decoded.build()
	if not is_valid(raw_dec) { return bad_target("invalid UTF-8 URL") }
	if bad_escape { return bad_target("invalid request path") }
	if raw_dec.length() == 0 {
		return HttpTargetResult(
			ok: true,
			has_host: has_host,
			path: "",
			query: query,
			host: host,
			reason: "",
		)
	}

	path := if u8(raw_dec, 0) == 47 {
		clean_posix_path(raw_dec)
	} else {
		raw_dec.decode_utf8() or ""
	}
	return HttpTargetResult(
		ok: true,
		has_host: has_host,
		path: path,
		query: query,
		host: host,
		reason: "",
	)
}

export type HttpTargetScan {
	clean Bool
	path_off, path_len, query_off, query_len Int
}

export fn http_target_scan_fast(hold data Bytes, off, len UInt) HttpTargetScan {
	total := data.length()
	if len <= 0 or off < 0 or off + len > total or data[off] != 47 {
		return HttpTargetScan(
			clean: false,
			path_off: 0,
			path_len: 0,
			query_off: 0,
			query_len: 0,
		)
	}

	end := off + len
	var i = off + 1
	var q_pos = -1
	var seg_start = off + 1

	while i < end {
		b := data[i].to_int()
		if b <= 32 or b >= 127 {
			return HttpTargetScan(
				clean: false,
				path_off: 0,
				path_len: 0,
				query_off: 0,
				query_len: 0,
			)
		}

		if q_pos < 0 {
			if b == 35 or b == 37 {
				return HttpTargetScan(
					clean: false,
					path_off: 0,
					path_len: 0,
					query_off: 0,
					query_len: 0,
				)
			}

			if b == 63 {
				sl := i - seg_start
				if (
					(
						sl == 1
						and seg_start < end
						and data[seg_start] == 46
					)
					or (
						sl == 2
						and seg_start + 1 < end
						and data[seg_start] == 46
						and data[seg_start + 1] == 46
					)
				) {
					return HttpTargetScan(
						clean: false,
						path_off: 0,
						path_len: 0,
						query_off: 0,
						query_len: 0,
					)
				}

				q_pos = i
			} else if b == 47 {
				sl := i - seg_start
				if (
					sl == 0
					or (
						sl == 1
						and seg_start < end
						and data[seg_start] == 46
					)
					or (
						sl == 2
						and seg_start + 1 < end
						and data[seg_start] == 46
						and data[seg_start + 1] == 46
					)
				) {
					return HttpTargetScan(
						clean: false,
						path_off: 0,
						path_len: 0,
						query_off: 0,
						query_len: 0,
					)
				}

				seg_start = i + 1
			}
		} else if b == 35 {
			return HttpTargetScan(
				clean: false,
				path_off: 0,
				path_len: 0,
				query_off: 0,
				query_len: 0,
			)
		}

		i += 1
	}

	if q_pos < 0 {
		sl := end - seg_start
		if (
			(sl == 1 and seg_start < end and data[seg_start] == 46)
			or (
				sl == 2
				and seg_start + 1 < end
				and data[seg_start] == 46
				and data[seg_start + 1] == 46
			)
		) {
			return HttpTargetScan(
				clean: false,
				path_off: 0,
				path_len: 0,
				query_off: 0,
				query_len: 0,
			)
		}

		return HttpTargetScan(
			clean: true,
			path_off: off,
			path_len: len,
			query_off: 0,
			query_len: 0,
		)
	}

	return HttpTargetScan(
		clean: true,
		path_off: off,
		path_len: q_pos - off,
		query_off: q_pos + 1,
		query_len: end - q_pos - 1,
	)
}

export fn http_target_parse(hold data Bytes, off, len UInt) HttpTargetResult {
	total := data.length()
	if len <= 0 or off < 0 or off + len > total {
		return bad_target("invalid request target")
	}

	end := off + len
	b0 := data[off].to_int()

	if b0 == 47 {
		var i = off + 1
		var frag_pos = -1
		var q_pos = -1
		var plain_clean = true
		var seg_start = off + 1

		while i < end {
			b := data[i].to_int()
			if b <= 32 or b == 127 { return bad_target("Bad Request") }

			if q_pos < 0 and frag_pos < 0 {
				if b == 35 {
					if plain_clean {
						sl := i - seg_start
						if (
							(
								sl == 1
								and seg_start < end
								and data[
									seg_start
								] == 46
							)
							or (
								sl == 2
								and seg_start + 1 < end
								and data[
									seg_start
								] == 46
								and data[
									seg_start + 1
								] == 46
							)
						) {
							plain_clean = false
						}
					}

					frag_pos = i
				} else if b == 63 {
					if plain_clean {
						sl := i - seg_start
						if (
							(
								sl == 1
								and seg_start < end
								and data[
									seg_start
								] == 46
							)
							or (
								sl == 2
								and seg_start + 1 < end
								and data[
									seg_start
								] == 46
								and data[
									seg_start + 1
								] == 46
							)
						) {
							plain_clean = false
						}
					}

					q_pos = i
				} else if plain_clean {
					if b == 37 {
						plain_clean = false
					} else if b == 47 {
						sl := i - seg_start
						if (
							sl == 0
							or (
								sl == 1
								and seg_start < end
								and data[
									seg_start
								] == 46
							)
							or (
								sl == 2
								and seg_start + 1 < end
								and data[
									seg_start
								] == 46
								and data[
									seg_start + 1
								] == 46
							)
						) {
							plain_clean = false
						}
						seg_start = i + 1
					}
				}
			} else if frag_pos < 0 and b == 35 {
				frag_pos = i
			}

			i += 1
		}

		rest_end := if frag_pos < 0 { end } else { frag_pos }
		path_len := if q_pos < 0 { rest_end - off } else { q_pos - off }
		q_off UInt := if q_pos < 0 { 0 } else { q_pos + 1 }
		q_len UInt := if q_pos < 0 { 0 } else { rest_end - q_pos - 1 }

		if q_pos < 0 and frag_pos < 0 and plain_clean {
			sl := rest_end - seg_start
			if (
				(sl == 1 and seg_start < end and data[seg_start] == 46)
				or (
					sl == 2
					and seg_start + 1 < end
					and data[seg_start] == 46
					and data[seg_start + 1] == 46
				)
			) {
				plain_clean = false
			}
		}

		if plain_clean {
			ptext := data.decode_utf8_range(off, off + path_len)
			if ptext == null { return bad_target("invalid UTF-8 URL") }

			var query = ""

			if q_len > 0 {
				qtext := data.decode_utf8_range(q_off, q_off + q_len)
				if qtext == null { return bad_target("invalid UTF-8 URL") }

				query = qtext
			}

			return HttpTargetResult(
				ok: true,
				has_host: false,
				path: ptext,
				query: query,
				host: "",
				reason: "",
			)
		}

		return finish_path_query(data, off, path_len, q_off, q_len, false, "")
	}

	var i = off

	while i < end {
		b := data[i].to_int()
		if b <= 32 or b == 127 { return bad_target("Bad Request") }

		i += 1
	}

	var rest_off = off
	var rest_end = end
	var has_host = false
	var host = ""

	if not (len == 1 and b0 == 42) {
		var abs_off = -1

		if eq_str_exact(data, off, end, "http://") {
			abs_off = off + 7
		} else if eq_str_exact(data, off, end, "https://") {
			abs_off = off + 8
		} else {
			return bad_target("invalid request target")
		}

		var auth_end UInt = abs_off

		while auth_end < end {
			c := data[auth_end].to_int()
			if c == 47 or c == 63 or c == 35 { break }

			auth_end += 1
		}

		auth_len := auth_end - abs_off
		if not http_valid_authority(data, abs_off, auth_len) {
			return bad_target("invalid Host")
		}

		has_host = true
		host = data.decode_utf8_range(abs_off, auth_end) or ""
		rest_off = auth_end
	}

	var k = rest_off

	while k < rest_end {
		if data[k] == 35 {
			rest_end = k
			break
		}

		k += 1
	}

	var q_pos = -1
	k = rest_off

	while k < rest_end {
		if data[k] == 63 {
			q_pos = k
			break
		}

		k += 1
	}

	path_off := rest_off
	path_len := if q_pos < 0 { rest_end - rest_off } else { q_pos - rest_off }
	q_off UInt := if q_pos < 0 { 0 } else { q_pos + 1 }
	q_len UInt := if q_pos < 0 { 0 } else { rest_end - q_pos - 1 }

	if path_len == 0 and has_host {
		var q = ""

		if q_len > 0 {
			qt := data.decode_utf8_range(q_off, q_off + q_len)
			if qt == null { return bad_target("invalid UTF-8 URL") }

			q = qt
		}

		return HttpTargetResult(
			ok: true,
			has_host: true,
			path: "/",
			query: q,
			host: host,
			reason: "",
		)
	}

	return finish_path_query(data, path_off, path_len, q_off, q_len, has_host, host)
}
