import (
	XmlAttribute, XmlNode from "@std/data/xml.ms",
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",
	is_ascii_alnum, is_ascii_letter, is_digit from "@std/unicode.ms",

	malformed_at from "@std/internal/runtime/errors.ms",
	place_of, utf8_width from "@std/internal/text/utf8.ms",
)

// Character classes, error positions and reference decoding for the XML parser
// (`@std/data/xml.ms`).

// A malformed-input error at byte offset `at`, with its line, column and reason.
fn invalid_at(doc &String, at UInt, reason &String) Error {
	place := place_of(doc.view_bytes(), at)
	return malformed_at("XML", place.line, place.column, reason)
}

fn within(code, low, high Int) Bool {
	return code >= low and code <= high
}

// XML 1.0 processes other 1.x versions using the same grammar (section 2.8).
fn is_version(text &String) Bool {
	return (
		text.starts_with("1.") and text.length() > 2
		and text.view(2, text.length()).scalar_values().all(c => is_digit(c))
	)
}

fn is_encoding_name(text &String) Bool {
	return (
		not text.is_empty()
		and is_ascii_letter(text.scalar_at(0, default: 0))
		and text.view(1, text.length()).scalar_values().all(
			c => is_ascii_alnum(c) or c == 0x2e or c == 0x5f or c == 0x2d
		)
	)
}

fn is_name_start_low(code Int) Bool {
	return (
		within(code, 0xc0, 0xd6) or within(code, 0xd8, 0xf6)
		or within(code, 0xf8, 0x2ff) or within(code, 0x370, 0x37d)
		or within(code, 0x37f, 0x1fff) or within(code, 0x200c, 0x200d)
	)
}

fn is_name_start_high(code Int) Bool {
	return (
		within(code, 0x2070, 0x218f) or within(code, 0x2c00, 0x2fef)
		or within(code, 0x3001, 0xd7ff) or within(code, 0xf900, 0xfdcf)
		or within(code, 0xfdf0, 0xfffd) or within(code, 0x10000, 0xeffff)
	)
}

fn is_ascii_name_extra(code Int) Bool {
	return code == 0x2d or code == 0x2e or is_digit(code)
}

fn is_non_ascii_start(code Int) Bool {
	return is_name_start_low(code) or is_name_start_high(code)
}

// XML 1.0 (Fifth Edition), productions [4] NameStartChar and [4a] NameChar. Letters are
// tested first: they are most names.
fn is_name_char(code Int, first Bool) Bool {
	if is_ascii_letter(code) { return true }

	if code < 0x80 {
		if code == 0x5f or code == 0x3a { return true }
		return not first and is_ascii_name_extra(code)
	}

	if is_non_ascii_start(code) { return true }
	if first { return false }

	return (code == 0xb7 or within(code, 0x300, 0x36f) or within(code, 0x203f, 0x2040))
}

// Whether a code point is in XML 1.0's Char production, which excludes NUL, most
// controls, and U+FFFE and U+FFFF.
fn is_xml_char(code Int) Bool {
	if code == 9 or code == 10 or code == 13 { return true }
	return (
		(code >= 32 and code <= 55295) or (code >= 57344 and code <= 65533)
		or (code >= 65536 and code <= 1114111)
	)
}

// The value of a character reference's digits, or null for an empty run, a sign, or any
// non-digit.
fn digits(text &String, radix Int) Int? {
	if text.is_empty() or text.starts_with("+") or text.starts_with("-") { return null }

	value := parse_int(text, radix)
	if value.is_error() { return null }

	return value.get_or(0)
}

fn scalar(doc &String, at UInt, value Int?) String! {
	if (value == null) or not is_xml_char(value) {
		return error(invalid_at(doc, at, "invalid character reference"))
	}

	text := from_scalars([(value)])
	if text.is_error() {
		return error(invalid_at(doc, at, "invalid character reference"))
	}

	return ok(text.get())
}

PREDEFINED_ENTITIES Map[String, String] := {
	"lt": "<", "gt": ">", "amp": "&", "quot": "\"", "apos": "'"
}

// The text a reference body (the part between `&` and `;`) stands for.
fn entity_text(entity, doc &String, here UInt) String! {
	predefined := PREDEFINED_ENTITIES.get(entity)
	if predefined != null { return ok(predefined.clone()) }
	if entity.starts_with("#x") {
		return scalar(doc, here, digits(entity.view(2, entity.length()), 16))
	}
	if entity.starts_with("#") {
		return scalar(doc, here, digits(entity.view(1, entity.length()), 10))
	}

	return error(invalid_at(doc, here, f"unknown entity `&{entity};`"))
}

// Decodes the five predefined entities and numeric references; any other `&name;` is
// invalid.
fn decode(text, doc &String, start UInt) String! {
	if not text.contains("&") { return ok(text.clone()) }

	var out = ""

	// Every piece after the first starts right after an `&`, so each is scanned once.
	pieces := text.split("&")
	out += pieces[0]

	// The byte offset in the document of the `&` that starts the current piece.
	var ampersand = start + pieces[0].length()

	for index in 1..pieces.length() {
		tail := pieces[index]
		here := ampersand
		ampersand += 1 + tail.length()

		end := tail.index_of(";")
		if end == null {
			return error(invalid_at(doc, here, "an entity reference must end with `;`"))
		}

		out += entity_text(tail.view(0, end), doc, here)?
		out += tail.view((end) + 1, tail.length())
	}

	return ok(out)
}

// The cursor and the prolog grammar of the XML parser (`@std/data/xml.ms`): names,
// comments, processing instructions, the XML declaration and the DOCTYPE, which is
// skipped and never expanded.

fn is_xml_space(c Int) Bool {
	return c == 32 or c == 9 or c == 10 or c == 13
}

// A name and value pair of the XML declaration.
type Declared {
	name, value String
}

fn public_id_char(c &String) Bool {
	code := c.scalar_at(0)
	return is_ascii_alnum(code) or " \r\n-'()+,./:=?;!*#@$_%".contains(c)
}

fn public_id_valid(text &String) Bool {
	return text.chars().all(c => public_id_char(c))
}

// A byte-offset cursor over the normalized document.
type Reader {
	text String
	at UInt
	max_depth UInt?
}

fn Reader.code() Int {
	if self.at >= self.text.length() { return -1 }
	return self.text.scalar_at(self.at, default: -1)
}

fn Reader.looking_at(literal &String) Bool {
	if self.at + literal.length() > self.text.length() { return false }
	return self.text.view(self.at, self.text.length()).starts_with(literal)
}

// The document text from byte `start` up to `end`.
fn Reader.span(start, end UInt) String {
	return self.text.slice(start, end)
}

fn Reader.done() Bool {
	return self.at >= self.text.length()
}

// A malformed-input error at the cursor.
fn Reader.invalid(reason &String) Error {
	return invalid_at(self.text, self.at, reason)
}

fn var Reader.skip_space() Void {
	limit := self.text.length()
	while (self.at < limit and is_xml_space(self.text.scalar_at(self.at, default: -1))) {
		self.at += 1
	}
}

// Consumes `literal` or fails.
fn var Reader.expect(literal &String) Void! {
	if not self.looking_at(literal) {
		return error(self.invalid(f"expected `{literal}`"))
	}

	self.at += literal.length()
}

// Returns the text up to `stop` and consumes it, or fails when `stop` never appears;
// `what` names the construct in that error, which points at `opened`, where it began.
fn var Reader.take_until(stop, what &String, opened UInt) String! {
	start := self.at
	hit := self.text.view(start, self.text.length()).index_of(stop)
	if hit == null {
		return error(invalid_at(self.text, opened, f"unterminated {what}"))
	}

	found := self.text.slice(start, start + hit)
	self.at = start + hit + stop.length()
	return ok(found)
}

// XML comments cannot contain a double hyphen or end with a hyphen.
fn var Reader.comment() String! {
	start := self.at
	self.expect("<!--")?

	text := self.take_until("-->", "comment", start)?
	if text.contains("--") or text.ends_with("-") {
		return error(invalid_at(
			self.text, start, "a comment cannot contain `--` or end with `-`"
		))
	}

	return ok(text)
}

fn var Reader.name() String! {
	start := self.at
	limit := self.text.length()

	while self.at < limit {
		code := self.text.scalar_at(self.at, default: -1)
		if not is_name_char(code, self.at == start) { break }

		self.at += utf8_width(code)
	}

	if self.at == start { return error(self.invalid("expected a name")) }

	return ok(self.span(start, self.at))
}

// The reserved target `xml` belongs to a declaration, never a processing
// instruction.
fn var Reader.instruction() Void! {
	start := self.at
	self.expect("<?")?

	target := self.name()?
	if target.length() == 3 and target.lower() == "xml" {
		return error(
			self.invalid(
				"the target `xml` is reserved for the XML declaration"
			)
		)
	}
	if not self.looking_at("?>") and not is_xml_space(self.code()) {
		return error(
			self.invalid(
				"expected whitespace or `?>` after the instruction target"
			)
		)
	}

	void self.take_until("?>", "processing instruction", start)?
}

// Reads a single- or double-quoted literal, returning its unquoted text.
fn var Reader.take_quoted(what &String) String! {
	quote_code := self.code()
	if quote_code != 0x22 and quote_code != 0x27 {
		return error(self.invalid(f"expected a quoted {what}"))
	}

	quote := if quote_code == 0x22 { "\"" } else { "'" }
	self.at += 1
	return self.take_until(quote, what, self.at - 1)
}

// Declaration values are literals, not entity-decoded XML attribute values.
fn var Reader.declaration_attribute() Declared! {
	name := self.name()?
	self.skip_space()
	self.expect("=")?
	self.skip_space()
	return ok(Declared(name, self.take_quoted("value")?))
}

// The `encoding` or `standalone` pseudo-attribute that follows `stage`: 0 after the
// version, 1 after the encoding, 2 after standalone. Returns the new stage.
fn var Reader.declaration_extra(stage Int) Int! {
	attribute_at := self.at
	attribute := self.declaration_attribute()?

	if attribute.name == "encoding" and stage == 0 {
		if not is_encoding_name(attribute.value) {
			return error(invalid_at(self.text, attribute_at, "invalid encoding name"))
		}
		return ok(1)
	}

	if attribute.name == "standalone" and stage < 2 {
		if attribute.value != "yes" and attribute.value != "no" {
			return error(
				invalid_at(
					self.text, attribute_at, "standalone must be `yes` or `no`"
				)
			)
		}
		return ok(2)
	}

	return error(invalid_at(
		self.text, attribute_at, f"unexpected `{attribute.name}` in the XML declaration"
	))
}

// XMLDecl: mandatory version, optional encoding, optional standalone, in that
// order.
fn var Reader.declaration() Void! {
	self.expect("<?xml")?
	if not is_xml_space(self.code()) {
		return error(self.invalid("expected whitespace after `<?xml`"))
	}

	self.skip_space()

	version_at := self.at
	version := self.declaration_attribute()?
	if version.name != "version" or not is_version(version.value) {
		return error(invalid_at(
			self.text, version_at, "the XML declaration must start with a 1.x `version`"
		))
	}

	var stage = 0

	while true {
		before := self.at
		self.skip_space()

		if self.looking_at("?>") {
			self.at += 2
			return ok()
		}

		if self.at == before {
			return error(self.invalid("expected whitespace or `?>`"))
		}

		stage = self.declaration_extra(stage)?
	}
}

// Skips a quoted literal; its contents never delimit markup.
fn var Reader.quoted(public_id Bool = false) Void! {
	start := self.at + 1
	text := self.take_quoted("literal")?
	if public_id and not public_id_valid(text) {
		return error(
			invalid_at(
				self.text, start, "invalid character in the public identifier"
			)
		)
	}
}

// Requires at least one whitespace scalar.
fn var Reader.require_space() Void! {
	before := self.at
	self.skip_space()
	if self.at == before { return error(self.invalid("expected whitespace")) }
}

// Skips a `<!...>` declaration of the internal subset, with quoted spans skipped so
// `>` inside them is plain text.
fn var Reader.skip_declaration() Void! {
	self.at += 2

	while not self.looking_at(">") {
		if self.done() {
			return error(self.invalid("unterminated declaration in the DOCTYPE"))
		}

		code := self.code()

		if code == 0x22 or code == 0x27 {
			self.quoted()?
		} else {
			self.at += utf8_width(code)
		}
	}

	self.at += 1
}

// One item of the internal subset: a comment, instruction, declaration or parameter
// reference.
fn var Reader.subset_item() Void! {
	if self.looking_at("<!--") {
		void self.comment()?
		return ok()
	}

	if self.looking_at("<?") { return self.instruction() }
	if self.looking_at("<!") { return self.skip_declaration() }

	if self.looking_at("%") {
		void self.take_until(";", "parameter entity reference", self.at)?
		return ok()
	}

	return error(self.invalid("unexpected content in the DOCTYPE internal subset"))
}

// XML 1.0 section 2.8 `intSubset`: declarations, comments, instructions and
// parameter references, with quoted spans skipped so `]` and `>` inside them are
// plain text.
fn var Reader.internal_subset() Void! {
	while true {
		self.skip_space()

		if self.looking_at("]") {
			self.at += 1
			return ok()
		}

		self.subset_item()?
	}
}

// The optional `SYSTEM` or `PUBLIC` external identifier of a DOCTYPE.
fn var Reader.external_id() Void! {
	if self.looking_at("SYSTEM") {
		self.at += 6
		self.require_space()?
		self.quoted()?
		self.skip_space()
	} else if self.looking_at("PUBLIC") {
		self.at += 6
		self.require_space()?
		self.quoted(public_id: true)?
		self.require_space()?
		self.quoted()?
		self.skip_space()
	}
}

// XML 1.0 section 2.8 `doctypedecl`: name, optional external identifier, optional
// internal subset.
fn var Reader.doctype() Void! {
	self.expect("<!DOCTYPE")?
	self.require_space()?
	void self.name()?
	self.skip_space()
	self.external_id()?

	if self.looking_at("[") {
		self.at += 1
		self.internal_subset()?
		self.skip_space()
	}

	self.expect(">")?
}

// Whether a `<?xml` declaration may start here: only the prolog may have one, before
// any whitespace or other markup.
fn Reader.declaration_here(allowed Bool, start UInt) Bool {
	return (
		allowed and self.at == start and self.looking_at("<?xml")
		and is_xml_space(self.text.scalar_at(self.at + 5, default: -1))
	)
}

// The prolog and the misc items after the root: comments and instructions, plus at
// most one DOCTYPE when `doctype_allowed`, which is skipped, never expanded.
fn var Reader.skip_misc(declaration_allowed, doctype_allowed Bool = false) Void! {
	start := self.at
	var doctype_open = doctype_allowed

	while true {
		self.skip_space()

		if self.looking_at("<?") {
			self.prolog_instruction(declaration_allowed, start)?
		} else if self.looking_at("<!--") {
			void self.comment()?
		} else if doctype_open and self.looking_at("<!DOCTYPE") {
			self.doctype()?
			doctype_open = false
		} else {
			break
		}
	}
}

// A `<?` item: the XML declaration where one is allowed, else a processing instruction.
fn var Reader.prolog_instruction(declaration_allowed Bool, start UInt) Void! {
	if self.declaration_here(declaration_allowed, start) { return self.declaration() }
	return self.instruction()
}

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
	value_at := reader.at + 1
	source := reader.take_quoted("attribute value")?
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
