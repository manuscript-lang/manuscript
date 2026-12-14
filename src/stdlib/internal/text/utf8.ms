import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	msrt_ucd_props_bytes from "@std/internal/abi/runtime.ms",
	to_u8 from "@std/internal/c/int.ms",
	invalid_data from "@std/internal/runtime/errors.ms",
	ascii_alnum, ascii_digit from "@std/internal/text/ascii.ms",
)

// The lead byte base and the divisor that leaves the first 6-bit group, by encoded
// size.
UTF8_LEAD := [0, 0, 0xC0, 0xE0, 0xF0]
UTF8_DIVISOR := [1, 1, 64, 4096, 262144]

// Appends the UTF-8 encoding of scalar value `scalar`, which must be at most U+10FFFF.
export fn append_utf8(var out &BytesBuilder, scalar Int) Void {
	size := utf8_width(scalar)
	var divisor = UTF8_DIVISOR[size]
	out.append(to_u8(UTF8_LEAD[size] + scalar / divisor))

	while divisor > 1 {
		divisor /= 64
		out.append(to_u8(0x80 + scalar / divisor % 64))
	}
}

// The number of bytes in the UTF-8 encoding of `scalar`; zero for a negative value.
export fn utf8_width(scalar Int) UInt {
	if scalar < 0 { return 0 }
	if scalar < 0x80 { return 1 }
	if scalar < 0x800 { return 2 }
	if scalar < 0x10000 { return 3 }

	return 4
}

// The bytes of the sequence that `lead` starts: 1 for ASCII, 2 to 4 for a lead byte,
// and 0 for a byte that starts no shortest-form scalar.
export fn utf8_sequence_size(lead Int) UInt {
	if lead < 0x80 { return 1 }
	if lead < 0xC2 or lead > 0xF4 { return 0 }
	if lead < 0xE0 { return 2 }

	return if lead < 0xF0 { 3 } else { 4 }
}

// `utf8_decode` results; a scalar is nonnegative, so these cannot collide with one.
export UTF8_INCOMPLETE := -1
export UTF8_INVALID := -2

// A decoded scalar and the bytes it took.
export type Utf8Rune {
	rune Int
	width UInt
}

// The scalar at `bytes[at]` and its width, or U+FFFD with width 1 for invalid or
// truncated UTF-8, so a scan always moves forward.
export fn decode_rune(bytes &Bytes, at, n UInt) Utf8Rune {
	lead := bytes[at].to_int()
	if lead < 0x80 { return Utf8Rune(lead, 1) }

	size := utf8_sequence_size(lead)
	rune := decode_sequence(bytes, at, n, lead, size)
	if rune < 0 { return Utf8Rune(0xFFFD, 1) }

	return Utf8Rune(rune, size)
}

// Decodes the strict, shortest-form scalar at `start` using only bytes before `stop`.
// Returns the scalar, `UTF8_INCOMPLETE` when the bytes are a proper prefix of one, or
// `UTF8_INVALID` for a malformed or overlong sequence, a surrogate or a value past
// U+10FFFF.
export fn utf8_decode(data &Bytes, start, stop UInt) Int {
	if start >= stop { return UTF8_INCOMPLETE }

	lead := data[start].to_int()
	if lead < 0x80 { return lead }

	return decode_sequence(data, start, stop, lead, utf8_sequence_size(lead))
}

// Decodes the multibyte sequence that `lead`, of encoded `size`, starts at `start`.
fn decode_sequence(data &Bytes, start, stop UInt, lead Int, size UInt) Int {
	if size == 0 { return UTF8_INVALID }
	if start + size > stop { return truncated(data, start, stop, lead) }

	second := data[start + 1].to_int()
	if not second_fits(lead, second) { return UTF8_INVALID }
	if size == 2 { return (lead & 0x1F) * 64 + (second & 0x3F) }

	third := data[start + 2].to_int()
	if (third & 0xC0) != 0x80 { return UTF8_INVALID }
	if size == 3 {
		return (lead & 0x0F) * 4096 + (second & 0x3F) * 64 + (third & 0x3F)
	}

	fourth := data[start + 3].to_int()
	if (fourth & 0xC0) != 0x80 { return UTF8_INVALID }

	return (
		(lead & 0x07) * 262144 + (second & 0x3F) * 4096 + (third & 0x3F) * 64
		+ (fourth & 0x3F)
	)
}

// A sequence cut off by `stop`: `UTF8_INCOMPLETE` when the bytes before `stop` could
// still begin a scalar, otherwise `UTF8_INVALID`.
fn truncated(data &Bytes, start, stop UInt, lead Int) Int {
	if start + 1 < stop and not second_fits(lead, data[start + 1].to_int()) {
		return UTF8_INVALID
	}

	for at in (start + 2)..stop {
		if (data[at].to_int() & 0xC0) != 0x80 { return UTF8_INVALID }
	}
	return UTF8_INCOMPLETE
}

// Whether `byte` may follow `lead` as its second byte: a continuation byte, narrowed
// after 0xE0 and 0xF0 to rule out overlong forms, after 0xED to rule out surrogates and
// after 0xF4 to stop at U+10FFFF.
fn second_fits(lead, byte Int) Bool {
	if (byte & 0xC0) != 0x80 { return false }

	return match lead {
		0xE0 => byte >= 0xA0
		0xED => byte <= 0x9F
		0xF0 => byte >= 0x90
		0xF4 => byte <= 0x8F
		_ => true
	}
}

// The one-based line and scalar column of a byte offset in UTF-8 text.
type TextPlace {
	line, column Int
}

// The place of byte offset `at` in `data`; an offset past the end is the end.
export fn place_of(data &Bytes, at UInt) TextPlace {
	var line = 1
	var column = 1
	end := if at < data.length() { at } else { data.length() }

	for index in 0..end {
		b := data[index]

		if b == b'\n' {
			line += 1
			column = 1
		} else if b < 128 or b >= 192 {
			column += 1
		}
	}

	return TextPlace(line: line, column: column)
}

UCD_MID_OFF UInt := 2176
UCD_LEAF_OFF UInt := 8896
UCD_PAL_OFF UInt := 21952

fn ucd_u16(ucd &Bytes, off UInt) UInt {
	return ucd[off].to_uint64() | (ucd[off + 1].to_uint64() << 8)
}

// The flags of `unicode_props`; the columns a scalar takes sit above them, in units of
// `PROP_COLUMNS`.
export PROP_PUNCTUATION UInt := 1
export PROP_SYMBOL UInt := 2
export PROP_MARK UInt := 4
export PROP_ALPHABETIC UInt := 8
export PROP_NUMERIC UInt := 16
export PROP_LOWERCASE UInt := 32
export PROP_UPPERCASE UInt := 64
export PROP_WHITESPACE UInt := 128
// A base with emoji presentation: it widens the cluster, and a variation selector 16
// after it completes the cluster.
PROP_EMOJI_BASE UInt := 256
// A pictograph that a zero-width joiner may join onto.
PROP_ZWJ_TARGET UInt := 512
// A base that a skin tone modifier may follow.
PROP_MODIFIER_BASE UInt := 1024
PROP_COLUMNS UInt := 2048

// Whether the flag `flag` is set in `props`.
export fn has_prop(props, flag UInt) Bool {
	return (props & flag) != 0
}

fn unicode_props_in(ucd &Bytes, scalar Int) UInt {
	if scalar < 0 or scalar > 0x10FFFF { return 0 }

	code := scalar.to_uint64() or 0
	ti := ucd[code / 512].to_uint64()
	mi := ucd_u16(ucd, UCD_MID_OFF + (ti * 32 + (code / 16) % 32) * 2)
	li := ucd[UCD_LEAF_OFF + mi * 16 + code % 16].to_uint64()
	return ucd_u16(ucd, UCD_PAL_OFF + li * 2)
}

export fn unicode_props(scalar Int) UInt {
	if scalar < 0 or scalar > 0x10FFFF { return 0 }
	return unicode_props_in(msrt_ucd_props_bytes(), scalar)
}

export fn unicode_is_alphanumeric(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 {
		return ascii_alnum(scalar)
	}

	props := unicode_props(scalar)
	return has_prop(props, PROP_ALPHABETIC | PROP_NUMERIC)
}

// Whether `rune` is an emoji skin tone modifier.
fn is_skin_tone(rune Int) Bool {
	return rune >= 0x1F3FB and rune <= 0x1F3FF
}

// Whether a display width cannot be taken: controls, U+2028 and U+2029.
fn is_unwidthable(rune Int) Bool {
	return (
		rune < 0x20 or (rune >= 0x7F and rune < 0xA0) or rune == 0x2028
		or rune == 0x2029
	)
}

// A scan after the ASCII prefix of `at` printable bytes; a digit, `#` or `*` may start
// a keycap sequence.
fn width_scan_after(bytes &Bytes, at UInt) WidthScan {
	if at == 0 { return WidthScan() }

	last := bytes.get(at - 1).to_int()
	keycap := last == 35 or last == 42 or ascii_digit(last)
	return WidthScan(
		total: at, head: if keycap { 1 } else { 0 }, previous: last, in_emoji: keycap
	)
}

// The width so far, and what the next scalar needs to know: the last scalar, whether
// the last cluster is an emoji, how wide its first scalar made it, and whether a joiner
// just followed.
type WidthScan {
	total, head UInt = 0
	previous Int = 0
	in_emoji, joiner Bool = false
}

// Widens the cluster to two columns.
fn var WidthScan.widen() Void {
	self.total += 2 - self.head
	self.head = 2
}

// Whether `rune` turns the emoji cluster after `prev` wide: a variation selector 16
// after a base with emoji presentation, or a skin tone modifier after a modifier base.
fn WidthScan.completes(ucd &Bytes, rune, prev Int) Bool {
	if not self.in_emoji { return false }
	if rune == 0xFE0F {
		return has_prop(unicode_props_in(ucd, prev), PROP_EMOJI_BASE)
	}

	return (
		is_skin_tone(rune) and has_prop(unicode_props_in(ucd, prev), PROP_MODIFIER_BASE)
	)
}

// Counts the columns of the next scalar.
fn var WidthScan.add(ucd &Bytes, rune Int) Void {
	prev := self.previous
	self.previous = rune

	joined := self.joiner
	self.joiner = false

	if rune == 0x200D {
		self.joiner = self.in_emoji
		return
	}

	props := unicode_props_in(ucd, rune)
	if (
		joined and self.head == 2
		and (is_skin_tone(rune) or has_prop(props, PROP_ZWJ_TARGET))
	) {
		return
	}

	if self.completes(ucd, rune, prev) {
		self.widen()
		return
	}

	columns := props / PROP_COLUMNS
	self.total += columns

	if columns > 0 {
		self.in_emoji = has_prop(props, PROP_EMOJI_BASE)
		self.head = if self.in_emoji { columns } else { 0 }
	}
}

// The length of the printable ASCII prefix of `bytes`.
fn ascii_prefix(bytes &Bytes) UInt {
	var at UInt = 0

	while at < bytes.length() {
		b := bytes.get(at).to_int()
		if b < 0x20 or b >= 0x7F { break }

		at += 1
	}

	return at
}

// Display width of text (ambiguous characters narrow); controls, U+2028 and U+2029 are
// EBADMSG.
export fn unicode_display_width(text &String) UInt! {
	bytes := text.view_bytes()
	n := bytes.length()
	var at = ascii_prefix(bytes)
	if at == n { return ok(n) }

	ucd := msrt_ucd_props_bytes()
	var scan = width_scan_after(bytes, at)

	while at < n {
		next := decode_rune(bytes, at, n)
		at += next.width
		if is_unwidthable(next.rune) {
			return error(invalid_data())
		}

		scan.add(ucd, next.rune)
	}

	return ok(scan.total)
}
