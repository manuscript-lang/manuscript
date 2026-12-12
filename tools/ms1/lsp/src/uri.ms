// `file:` URIs and the paths they name. Port of src/lsp/lsp_uri.c.
import BytesBuilder from "@std/bytes.ms"

fn hex_value(b UInt8) Int {
	if b >= 48 and b <= 57 { return (b - 48).to_int() }
	if b >= 97 and b <= 102 { return (b - 87).to_int() }
	if b >= 65 and b <= 70 { return (b - 55).to_int() }

	return -1
}

fn unescape(text &String) String? {
	bytes := text.view_bytes()
	var out = BytesBuilder()
	var at = 0

	while at < bytes.length().to_int_wrapping() {
		b := bytes.get(at.to_uint64_wrapping())

		if b != 37 {
			out.append(b)
			at += 1
			continue
		}

		if at + 3 > bytes.length().to_int_wrapping() { return null }

		high := hex_value(bytes.get((at + 1).to_uint64_wrapping()))
		low := hex_value(bytes.get((at + 2).to_uint64_wrapping()))
		if high < 0 or low < 0 { return null }

		out.append((high * 16 + low).to_uint8() or 0)
		at += 3
	}

	return out.drain().decode_utf8()
}

// Whether `uri` uses the `manuscript-stdlib:` scheme of the bundled modules.
export fn is_standard_library(uri &String) Bool => uri.starts_with("manuscript-stdlib:")

// The path a `file:` URI names, or `null` for another scheme or a bad escape.
export fn uri_to_path(uri &String) String? {
	if not uri.lower().starts_with("file:") { return null }

	var rest = uri.slice(5, uri.length())
	hash := rest.index_of("#")
	if hash != null { rest = rest.slice(0, hash) }

	query := rest.index_of("?")
	if query != null { rest = rest.slice(0, query) }

	if rest.starts_with("//") {
		after := rest.slice(2, rest.length())
		slash := after.index_of("/")
		rest = ""
		if slash != null {
			rest = after.slice(slash, after.length())
		}
	}

	path := unescape(rest)
	if path == null { return null }

	// `/D:/dir` is the drive path `D:/dir`.
	bytes := path.view_bytes()

	if bytes.length() >= 3 and bytes.get(0) == 47 and bytes.get(2) == 58 {
		letter := bytes.get(1)
		if (letter >= 65 and letter <= 90) or (letter >= 97 and letter <= 122) {
			return path.slice(1, path.length())
		}
	}

	return path
}

fn keeps(b UInt8) Bool {
	if (b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122) {
		return true
	}
	return KEPT.contains(b)
}

KEPT List[UInt8] := [45, 95, 46, 126, 36, 38, 43, 44, 47, 58, 59, 61, 64]

fn hex_byte(b UInt8) String {
	digits := "0123456789ABCDEF"
	high := (b / 16).to_int()
	low := (b % 16).to_int()
	return (
		digits.slice(high.to_uint64_wrapping(), (high + 1).to_uint64_wrapping())
		+ digits.slice(low.to_uint64_wrapping(), (low + 1).to_uint64_wrapping())
	)
}

// The `file:` URI of `path`.
export fn path_to_uri(path &String) String {
	bytes := path.view_bytes()
	var out = BytesBuilder()
	out.append_bytes("file://".to_bytes())
	if bytes.length() >= 2 and bytes.get(0) != 47 and bytes.get(1) == 58 {
		out.append(47)
	}

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping())

		if keeps(b) {
			out.append(b)
		} else {
			out.append_bytes(("%" + hex_byte(b)).to_bytes())
		}
	}

	return out.drain().decode_utf8() or path.clone()
}

// The module name of a `manuscript-stdlib:` URI (`manuscript-stdlib:///bytes.ms` names
// `bytes.ms`), or `null` for another scheme or a malformed URI.
export fn standard_module(uri &String) String? {
	scheme := "manuscript-stdlib:"
	if not uri.starts_with(scheme) { return null }

	rest := uri.slice(scheme.length(), uri.length())
	if rest.starts_with("///") {
		return rest.slice(3, rest.length()).clone()
	}
	if rest.starts_with("/") and not rest.starts_with("//") {
		return rest.slice(1, rest.length()).clone()
	}

	return null
}
