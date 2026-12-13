import (
	XmlAttribute, XmlNode from "@std/data/xml.ms",

	utf8_width from "@std/internal/text/utf8.ms",
	Reader from "@std/internal/xml/reader.ms",
	decode, invalid_at, is_xml_char from "@std/internal/xml/text.ms",
)

// Builds the tree of an XML document: the element, text and markup grammar over a
// `Reader`.

// An element with fewer attributes than this checks duplicate names by scanning them.
ATTRIBUTE_SCAN_LIMIT UInt := 16

fn duplicate_attribute(reader &Reader, name_at UInt, name &String) Error {
	return invalid_at(reader.text, name_at, f"duplicate attribute `{name}`")
}

// Fails when `name` is already an attribute. A short list is scanned; a long one moves
// to a set so names are checked in constant time.
fn check_duplicate(
	reader &Reader, attributes &List[XmlAttribute], var seen &Set[String], name &String,
	name_at UInt
) Void! {
	if attributes.length() < ATTRIBUTE_SCAN_LIMIT {
		for existing in attributes {
			if existing.name == name {
				return error(duplicate_attribute(reader, name_at, name))
			}
		}
		return ok()
	}

	if seen.is_empty() {
		for existing in attributes { seen.add(existing.name.clone()) }
	}
	if seen.contains(name) {
		return error(duplicate_attribute(reader, name_at, name))
	}

	seen.add(name.clone())
}

// The quoted source of an attribute value, with literal tabs and line ends turned into
// spaces (XML 1.0 section 3.3.3); references are decoded afterwards.
fn attribute_source(var reader &Reader) String! {
	quote_code := reader.code()
	if quote_code != 0x22 and quote_code != 0x27 {
		return error(reader.invalid("expected a quoted attribute value"))
	}

	quote := if quote_code == 0x22 { "\"" } else { "'" }
	reader.at += 1

	value_at := reader.at
	source := reader.take_until(quote, "attribute value", value_at - 1)?
	if source.contains("<") {
		return error(invalid_at(
			reader.text, value_at, "`<` is not allowed in an attribute value"
		))
	}
	if source.contains("\n") or source.contains("\t") {
		return ok(source.replace("\n", " ").replace("\t", " "))
	}

	return ok(source)
}

fn attribute(
	var reader &Reader, attributes &List[XmlAttribute], var seen &Set[String]
) XmlAttribute! {
	name_at := reader.at
	name := reader.name()?
	reader.skip_space()
	reader.expect("=")?
	reader.skip_space()

	value_at := reader.at + 1
	raw := attribute_source(reader)?
	check_duplicate(reader, attributes, seen, name, name_at)?
	return ok(XmlAttribute(name: name, value: decode(raw, reader.text, value_at)?))
}

// Reads the attributes after a tag name, and returns whether the tag is self-closing.
fn start_tag(var reader &Reader, var attributes &List[XmlAttribute]) Bool! {
	var seen = Set[String]()

	while true {
		before := reader.at
		reader.skip_space()

		separated := reader.at > before
		here := reader.code()

		if here == 0x2f and reader.text.scalar_at(reader.at + 1, default: -1) == 0x3e {
			reader.at += 2
			return ok(true)
		}

		if here == 0x3e {
			reader.at += 1
			return ok(false)
		}

		// Attributes are separated by whitespace, so `a="1"b="2"` is malformed.
		if not separated {
			return error(reader.invalid("attributes must be separated by whitespace"))
		}

		next := attribute(reader, attributes, seen)?
		attributes.append(next)
	}
}

// Consumes `</name>`, whose name must match the open element.
fn close_tag(var reader &Reader, name &String) Void! {
	reader.at += 2

	closing_at := reader.at
	closing := reader.name()?
	if closing != name {
		return error(invalid_at(
			reader.text, closing_at, f"closing tag `{closing}` does not match `{name}`"
		))
	}

	reader.skip_space()
	reader.expect(">")?
}

// A run of character data up to the next `<`.
fn text_run(var reader &Reader, var children &List[XmlNode]) Void! {
	text_at := reader.at
	hit := reader.text.view(text_at, reader.text.length()).index_of("<")

	if hit != null {
		reader.at = text_at + hit
	} else {
		reader.at = reader.text.length()
	}

	raw := reader.span(text_at, reader.at)
	if raw.contains("]]>") {
		return error(invalid_at(reader.text, text_at, "`]]>` is not allowed in text"))
	}

	children.append(XmlText(decode(raw, reader.text, text_at)?))
}

// The construct after a `<` that is not a closing tag; `next` is the byte after it.
fn markup(var reader &Reader, next Int, depth UInt, var children &List[XmlNode]) Void! {
	if next == 0x21 and reader.looking_at("<!--") {
		children.append(XmlComment(reader.comment()?))
		return ok()
	}

	if next == 0x21 and reader.looking_at("<![CDATA[") {
		reader.at += 9

		cdata := reader.take_until("]]>", "CDATA section", reader.at - 9)?
		children.append(XmlText(cdata))
		return ok()
	}

	if next == 0x3f { return reader.instruction() }

	children.append(element(reader, depth + 1)?)
}

// The children and closing tag of an element whose start tag is read.
fn content(
	var reader &Reader, name String, attributes List[XmlAttribute], depth UInt
) XmlNode! {
	var children = List[XmlNode]()

	while true {
		if reader.done() {
			return error(reader.invalid(f"the element `{name}` is never closed"))
		}

		// The first two bytes pick the construct, so the literals are tested only
		// when they could match.
		opens := reader.code() == 0x3c
		next := if opens {
			reader.text.scalar_at(reader.at + 1, default: -1)
		} else {
			-1
		}

		if opens and next == 0x2f {
			close_tag(reader, name)?
			return ok(XmlElement(name, attributes, children))
		}

		if opens {
			markup(reader, next, depth, children)?
		} else {
			text_run(reader, children)?
		}
	}
}

fn element(var reader &Reader, depth UInt) XmlNode! {
	limit := reader.max_depth
	if limit != null and depth > limit {
		return error(Error("XML: limit exceeded", kind: "EOVERFLOW"))
	}

	reader.expect("<")?

	name := reader.name()?
	var attributes = List[XmlAttribute]()
	if start_tag(reader, attributes)? {
		return ok(XmlElement(name, attributes, List[XmlNode]()))
	}

	return content(reader, name, attributes, depth)
}

// XML 1.0 section 2.11: `\r\n` and a lone `\r` reach the parser as `\n`; `&#13;` is
// unaffected.
fn normalize(text &String) String {
	var normalized = if text.contains("\r") {
		text.replace("\r\n", "\n").replace("\r", "\n")
	} else {
		text.clone()
	}
	if normalized.starts_with("\u{feff}") {
		normalized = normalized.slice(3, normalized.length())
	}
	return normalized
}

// XML's Char production applies even to discarded comments and instructions.
fn check_chars(text &String) Void! {
	var index UInt = 0
	count := text.length()

	while index < count {
		code := text.scalar_at(index, default: 0)

		// Printable ASCII is nearly all of a document.
		if code >= 32 and code < 127 {
			index += 1
			continue
		}

		if not is_xml_char(code) {
			return error(invalid_at(
				text, index,
				f"invalid character U+{code.to_hex().pad_start(4, "0").upper()}"
			))
		}

		index += utf8_width(code)
	}
}

// The root element of the document `text`; see `data/xml.ms` `parse`.
export fn xml_parse_root(text &String, max_depth UInt?) XmlNode! {
	limit := max_depth
	if limit != null and limit == 0 {
		return error(Error("XML: invalid input", kind: "EINVAL"))
	}

	normalized := normalize(text)
	check_chars(normalized)?

	var reader = Reader(text: normalized, at: 0, max_depth: max_depth)
	reader.skip_misc(declaration_allowed: true, doctype_allowed: true)?
	if not reader.looking_at("<") {
		return error(reader.invalid("expected the root element"))
	}

	root := element(reader, 1)?
	reader.skip_misc()?
	if not reader.done() {
		return error(reader.invalid("unexpected content after the root element"))
	}

	return ok(root)
}
