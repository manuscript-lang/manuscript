// ms: allow_effect ffi

// Packed 3-level Unicode 17/16 property & width tables (0 mismatches vs PCRE2 +
// unicode-width), stored in `src/runtime/std/ucd_props.bin` (`ms_ucd_props`).

import (
	Bytes from "@std/bytes.ms",
	pointer_to from "@std/c.ms",

	ms_ucd_props_at from "@std/internal/abi/data.ms",
	memcpy from "@std/internal/c/memory.ms",
	invalid_data from "@std/internal/runtime/errors.ms",
	ascii_alnum, ascii_digit from "@std/internal/text/ascii.ms",
	decode_rune from "@std/internal/text/utf8.ms",
)

UCD_MID_OFF UInt := 2176
UCD_LEAF_OFF UInt := 8896
UCD_PAL_OFF UInt := 21952

fn ucd_u8(off UInt) UInt {
	var b UInt8 = 0
	void memcpy(pointer_to(b), ms_ucd_props_at(off), 1)
	return b.to_uint64()
}

fn ucd_u16(off UInt) UInt {
	var w UInt16 = 0
	void memcpy(pointer_to(w), ms_ucd_props_at(off), 2)
	return w.to_uint64()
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
export PROP_EMOJI_BASE UInt := 256
// A pictograph that a zero-width joiner may join onto.
export PROP_ZWJ_TARGET UInt := 512
// A base that a skin tone modifier may follow.
export PROP_MODIFIER_BASE UInt := 1024
PROP_COLUMNS UInt := 2048

// Whether the flag `flag` is set in `props`.
export fn has_prop(props, flag UInt) Bool {
	return (props & flag) != 0
}

export fn unicode_props(scalar Int) UInt {
	if scalar < 0 or scalar > 0x10FFFF { return 0 }

	code := scalar.to_uint64() or 0
	ti := ucd_u8(code / 512)
	mi := ucd_u16(UCD_MID_OFF + (ti * 32 + (code / 16) % 32) * 2)
	li := ucd_u8(UCD_LEAF_OFF + mi * 16 + code % 16)
	return ucd_u16(UCD_PAL_OFF + li * 2)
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
	if at == 0 {
		return WidthScan(total: 0, head: 0, previous: 0, in_emoji: false, joiner: false)
	}

	last := bytes.get(at - 1).to_int()
	keycap := last == 35 or last == 42 or ascii_digit(last)
	return WidthScan(
		total: at, head: if keycap { 1 } else { 0 }, previous: last, in_emoji: keycap,
		joiner: false
	)
}

// The width so far, and what the next scalar needs to know: the last scalar, whether
// the last cluster is an emoji, how wide its first scalar made it, and whether a joiner
// just followed.
type WidthScan {
	total, head UInt
	previous Int
	in_emoji, joiner Bool
}

// Widens the cluster to two columns.
fn var WidthScan.widen() Void {
	self.total += 2 - self.head
	self.head = 2
}

// Whether `rune` turns the emoji cluster after `prev` wide: a variation selector 16
// after a base with emoji presentation, or a skin tone modifier after a modifier base.
fn WidthScan.completes(rune, prev Int) Bool {
	if not self.in_emoji { return false }
	if rune == 0xFE0F { return has_prop(unicode_props(prev), PROP_EMOJI_BASE) }

	return is_skin_tone(rune) and has_prop(unicode_props(prev), PROP_MODIFIER_BASE)
}

// Counts the columns of the next scalar.
fn var WidthScan.add(rune Int) Void {
	prev := self.previous
	self.previous = rune

	joined := self.joiner
	self.joiner = false

	if rune == 0x200D {
		self.joiner = self.in_emoji
		return
	}

	props := unicode_props(rune)
	if (
		joined and self.head == 2
		and (is_skin_tone(rune) or has_prop(props, PROP_ZWJ_TARGET))
	) {
		return
	}

	if self.completes(rune, prev) {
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

	var scan = width_scan_after(bytes, at)

	while at < n {
		next := decode_rune(bytes, at, n)
		at += next.width
		if is_unwidthable(next.rune) {
			return error(invalid_data())
		}

		scan.add(next.rune)
	}

	return ok(scan.total)
}
