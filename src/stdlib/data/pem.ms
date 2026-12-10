import (
	Bytes from "@std/bytes.ms",
	base64_decode, base64_encode from "@std/data/encoding.ms",
)

/*
PEM (RFC 7468) text armor: `-----BEGIN LABEL-----`, base64 body, `-----END LABEL-----`.
Certificates, keys and CSRs travel as PEM blocks; `parse` finds every block in a text and
`encode_all` writes blocks back with 64-column lines.

<!-- manuscript-example: {"mode":"fragment","given":["text String"]} -->
```manuscript
import PemBlock, encode_all, parse from "@std/data/pem.ms"
blocks := parse(text)?
print(blocks[0].label)         // "CERTIFICATE"
print(blocks[0].data.length())  // decoded DER byte count
print(encode_all([PemBlock(label: "NOTE", data: "hi".to_bytes())]))
```
*/

// One PEM block: its label, optional RFC 1421 style headers, and decoded body bytes.
export type PemBlock {
	// Text between `BEGIN ` and the closing dashes, such as `CERTIFICATE`.
	label String
	// Decoded body bytes; empty for a block with no body lines.
	data Bytes
	// Header fields written before the body, in order; empty for modern PEM.
	headers Map[String, String] = Map[String, String]()
}

BEGIN := "-----BEGIN "
END := "-----END "
DASHES := "-----"

fn bad_armor() Error {
	return Error("PEM: invalid armor", kind: "EBADMSG")
}

// The block being read: its label, the Base64 body so far, and its headers.
type Armor {
	label, body String
	headers Map[String, String]
	in_headers Bool
}

fn opens_block(line &String) Bool {
	return line.starts_with(BEGIN) and line.ends_with(DASHES) and line.length() >= 16
}

fn open_armor(line &String) Armor {
	return Armor(
		label: line.view(BEGIN.length(), line.length() - DASHES.length()).clone(),
		body: "", headers: Map[String, String](), in_headers: true
	)
}

// Adds a line inside a block: a `Name: value` header while headers are allowed, else
// body.
fn add_line(var armor &Armor, line &String) Void {
	if armor.in_headers and line.contains(":") {
		at := line.index_of(":") or 0
		armor.headers.add(
			line.view(0, at).trim().clone(),
			line.view(at + 1, line.length()).trim().clone()
		)
		return
	}

	armor.in_headers = false
	armor.body += line
}

// The block that the `END` line `line` closes.
fn close_block(armor &Armor, line &String) PemBlock! {
	closing := line.view(END.length(), line.length())
	if closing != f"{armor.label}{DASHES}" { return error(bad_armor()) }

	data := base64_decode(armor.body)
	if data.is_error() { return error(Error("PEM: invalid data", kind: "EBADMSG")) }

	return ok(PemBlock(
		label: armor.label.clone(), headers: armor.headers.clone(), data: data.get()
	))
}

// Parses every PEM block in `text`. Text outside blocks is ignored, and a text without
// blocks gives an empty list. Mismatched, nested or unterminated armor, or a body that
// is not valid Base64, returns an `Error` with kind `EBADMSG`.
export fn parse(text &String) List[PemBlock]! {
	var blocks = List[PemBlock]()
	var open = false
	var armor = Armor(
		label: "", body: "", headers: Map[String, String](), in_headers: false
	)

	for raw in text.lines() {
		line := raw.trim()

		if not open {
			open = opens_block(line)
			if open { armor = open_armor(line) }
			continue
		}

		if line.starts_with(END) {
			blocks.append(close_block(armor, line)?)
			open = false
			continue
		}

		if line.starts_with(BEGIN) { return error(bad_armor()) }

		add_line(armor, line)
	}

	if open { return error(bad_armor()) }

	return ok(blocks)
}

// Encodes one block with headers first, then the body in 64-character base64 lines,
// ending with a newline.
export fn encode_block(block &PemBlock) String {
	body := base64_encode(block.data)
	var out = ""
	out.reserve(body.length() + body.length() / 64 + block.label.length() * 2 + 40)
	out += f"{BEGIN}{block.label}{DASHES}\n"

	if not block.headers.is_empty() {
		for entry in block.headers {
			out += f"{entry.key}: {entry.value}\n"
		}
		out += "\n"
	}

	var at UInt = 0
	total := body.length()

	while at < total {
		stop := if at + 64 < total { at + 64 } else { total }
		out += body.view(at, stop)
		out += "\n"
		at = stop
	}

	out += f"{END}{block.label}{DASHES}\n"
	return out
}

// Encodes blocks in order into one PEM text; the result parses back to equal blocks.
export fn encode_all(blocks &List[PemBlock]) String {
	var out = ""
	for block in blocks {
		out += encode_block(block)
	}
	return out
}
