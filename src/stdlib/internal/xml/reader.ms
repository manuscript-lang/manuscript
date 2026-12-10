// The cursor and the prolog grammar of the XML parser (`@std/data/xml.ms`): names,
// comments, processing instructions, the XML declaration and the DOCTYPE, which is
// skipped and never expanded.
import (
	utf8_width from "@std/internal/text/utf8.ms",
	invalid_at,
	is_encoding_name,
	is_name_char,
	is_space_code,
	is_version from "@std/internal/xml/text.ms",
)

// A name and value pair of the XML declaration.
type Declared {
	name, value String
}

fn public_id_char(c &String) Bool {
	code := c.scalar_at(0)
	alphanumeric := (
		(code >= 0x41 and code <= 0x5a) or (code >= 0x61 and code <= 0x7a)
		or (code >= 0x30 and code <= 0x39)
	)
	return alphanumeric or " \r\n-'()+,./:=?;!*#@$_%".contains(c)
}

fn public_id_valid(text &String) Bool {
	for c in text.chars() {
		if not public_id_char(c) { return false }
	}
	return true
}

// A byte-offset cursor over the normalized document.
export type Reader {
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
	while self.at < limit and is_space_code(self.text.scalar_at(self.at, default: -1)) {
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
	if not self.looking_at("?>") and not is_space_code(self.code()) {
		return error(
			self.invalid(
				"expected whitespace or `?>` after the instruction target"
			)
		)
	}

	void self.take_until("?>", "processing instruction", start)?
}

// Declaration values are literals, not entity-decoded XML attribute values.
fn var Reader.declaration_attribute() Declared! {
	name := self.name()?
	self.skip_space()
	self.expect("=")?
	self.skip_space()

	quote_code := self.code()
	if quote_code != 0x22 and quote_code != 0x27 {
		return error(self.invalid("expected a quoted value"))
	}

	quote := if quote_code == 0x22 { "\"" } else { "'" }
	self.at += 1

	value := self.take_until(quote, "quoted value", self.at - 1)?
	return ok(Declared(name, value))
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
	if not is_space_code(self.code()) {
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
	quote_code := self.code()
	if quote_code != 0x22 and quote_code != 0x27 {
		return error(self.invalid("expected a quoted literal"))
	}

	quote := if quote_code == 0x22 { "\"" } else { "'" }
	self.at += 1

	start := self.at
	text := self.take_until(quote, "quoted literal", start - 1)?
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
		and is_space_code(self.text.scalar_at(self.at + 5, default: -1))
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
