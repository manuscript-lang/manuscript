import (
	Bytes from "@std/bytes.ms",

	K_DOCTYPE from "@std/internal/html/consts.ms",
	Attr, Parser, alloc, append_child from "@std/internal/html/parser.ms",
	QUIRKY_IDS, ascii_equal_fold, is_space, lower_scalars,
	valid_boundary from "@std/internal/html/text.ms",
)

// Public identifiers that put the document in quirks mode on their own.
QUIRKY_EXACT := [
	"-//w3o//dtd w3 html strict 3.0//en//", "-/w3d/dtd html 4.0 transitional/en", "html"
]
// Public identifier prefixes that put the document in quirks mode without a system
// identifier.
QUIRKY_WITHOUT_SYSTEM := [
	"-//w3c//dtd html 4.01 frameset//", "-//w3c//dtd html 4.01 transitional//"
]
// The system identifier that puts the document in quirks mode.
QUIRKY_SYSTEM := "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd"

// The public and system identifiers read from a doctype, and how far the scan got.
type DoctypeIds {
	// The identifiers read so far: `public` and `system` with their values.
	found List[Attr] = []
	// The keyword being read: `public`, `system`, or empty once both are read.
	key String = ""
	pos UInt = 0
}

// The first position at or after `pos` that is not whitespace.
fn skip_whitespace(b &Bytes, size, pos UInt) UInt {
	var at = pos
	while at < size and is_space(b.get(at).to_int()) {
		at += 1
	}
	return at
}

// Reads one quoted identifier for the current keyword; false when none follows.
fn read_identifier(b &Bytes, size UInt, var ids &DoctypeIds) Bool {
	ids.pos = skip_whitespace(b, size, ids.pos)
	if ids.pos >= size { return false }

	quote := b.get(ids.pos)
	if quote != b'"' and quote != b'\'' { return false }

	start := ids.pos + 1
	end := b.view(0, size).index_of_byte(quote, start) or size
	ids.found.append(Attr(
		key: ids.key.clone(), value: b.view(start, end).decode_utf8() or "", ns: ""
	))
	ids.pos = size.min(end + 1)

	if ids.key == "public" {
		ids.key = "system"
	} else {
		ids.key = ""
	}

	return true
}

// Reads the `public` and `system` identifiers that follow the name, starting at the
// keyword.
fn read_identifiers(b &Bytes, size, pos UInt) DoctypeIds {
	var ids = DoctypeIds()
	ids.key = lower_scalars(b.view(pos, pos + 6).decode_utf8() or "")
	ids.pos = pos + 6
	if not valid_boundary(b, ids.pos) { ids.pos = size }
	if ids.key == "" { ids.key = "?" }
	while ids.key == "public" or ids.key == "system" {
		if not read_identifier(b, size, ids) { break }
	}
	return ids
}

// Whether a public identifier puts the document in quirks mode, given how many
// identifiers there are.
fn public_id_quirky(public_id &String, count UInt) Bool {
	if QUIRKY_EXACT.contains(public_id) { return true }

	for id in QUIRKY_IDS {
		if public_id.starts_with(id) { return true }
	}
	if count != 1 { return false }

	for id in QUIRKY_WITHOUT_SYSTEM {
		if public_id.starts_with(id) { return true }
	}
	return false
}

// Whether the identifiers put the document in quirks mode.
fn identifiers_quirky(found &List[Attr]) Bool {
	if found.is_empty() { return false }

	first := found[0]
	if (
		first.key == "public"
		and public_id_quirky(lower_scalars(first.value), found.length())
	) {
		return true
	}

	last := found[found.length() - 1]
	return last.key == "system" and ascii_equal_fold(last.value, QUIRKY_SYSTEM)
}

// Parses the contents of a doctype token into a doctype node under the document,
// returning whether it puts the document in quirks mode.
export fn add_doctype(var p &Parser, text &String) Bool {
	b := text.view_bytes()
	size := b.length()
	var space UInt = 0
	while space < size and not is_space(b.get(space).to_int()) {
		space += 1
	}

	name := b.view(0, space).decode_utf8() or ""
	node := alloc(p, K_DOCTYPE, 0, lower_scalars(name))
	append_child(p, 1, node)

	pos := skip_whitespace(b, size, space)
	if size - pos < 6 { return name != "html" or pos < size }

	ids := read_identifiers(b, size, pos)
	p.nodes[node].attrs = ids.found.clone()
	if ids.key != "" or ids.pos < size { return true }

	return name != "html" or identifiers_quirky(ids.found)
}
