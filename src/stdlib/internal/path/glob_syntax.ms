import (
	Bytes from "@std/bytes.ms",

	MAX_NESTING from "@std/internal/path/glob_brace.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

type ClassRange {
	low, high Int
}

export enum AtomKind {
	Star
	Any
	Class
	Literal
	Group
}

// The operator before an extended glob group: `@(a|b)` is one, `+(...)` one or more,
// `?(...)` optional, `!(...)` anything but, `*(...)` zero or more.
export enum GroupKind {
	One
	OneOrMore
	Optional
	Not
	ZeroOrMore
}

fn group_kind_of(operator Int) GroupKind {
	return match operator {
		43 => GroupKind.OneOrMore
		63 => GroupKind.Optional
		33 => GroupKind.Not
		42 => GroupKind.ZeroOrMore
		_ => GroupKind.One
	}
}

export type GlobAtom {
	kind AtomKind
	literal Int = 0
	negated Bool = false
	ranges List[ClassRange] = []
	group_kind GroupKind = GroupKind.One
	alternatives List[GlobSeq] = []
}

export type GlobSeq {
	atoms List[GlobAtom]
}

fn class_end(chars &List[Int], start, limit UInt) UInt? {
	var escaped = false

	for i in (start + 1)..limit {
		c := chars[i]

		if escaped {
			escaped = false
		} else if c == 92 {
			escaped = true
		} else if c == 93 {
			return i
		}
	}

	return null
}

type ClassMember {
	code Int
	next UInt
}

fn parse_class_member(chars &List[Int], pos, tok_end UInt) ClassMember? {
	if pos >= tok_end { return null }

	first := chars[pos]
	if first == 45 or first == 93 { return null }

	var at UInt = pos

	if first == 92 {
		at += 1
		if at >= tok_end { return null }
	}

	code := chars[at]
	next := at + 1
	if next >= tok_end { return null }

	return ClassMember(code: code, next: next)
}

type ParsedAtom {
	atom GlobAtom
	used UInt
}

type ParsedRange {
	range ClassRange
	next UInt
}

fn parse_class_range(chars &List[Int], pos, tok_end UInt) ParsedRange? {
	low_m := parse_class_member(chars, pos, tok_end)
	if low_m == null { return null }
	if low_m.next >= tok_end or chars[low_m.next] != 45 {
		return ParsedRange(
			range: ClassRange(low: low_m.code, high: low_m.code), next: low_m.next
		)
	}

	high_m := parse_class_member(chars, low_m.next + 1, tok_end)
	if high_m == null { return null }

	return ParsedRange(
		range: ClassRange(low: low_m.code, high: high_m.code), next: high_m.next
	)
}

fn parse_class(chars &List[Int], start, limit UInt) ParsedAtom! {
	end_idx := class_end(chars, start, limit)
	if end_idx == null { return error(invalid_input()) }

	tok_end := end_idx + 1
	var pos UInt = start + 1
	negated := tok_end - start > 1 and (chars[pos] == 94 or chars[pos] == 33)
	if negated { pos += 1 }

	var ranges = List[ClassRange]()

	while true {
		if pos < tok_end and chars[pos] == 93 and not ranges.is_empty() { break }

		parsed := parse_class_range(chars, pos, tok_end)
		if parsed == null { return error(invalid_input()) }

		pos = parsed.next
		ranges.append(parsed.range)
	}

	return ok(ParsedAtom(
		atom: GlobAtom(kind: AtomKind.Class, negated: negated, ranges: ranges),
		used: tok_end - start
	))
}

fn is_group_start(chars &List[Int], at, limit UInt) Bool {
	if at + 1 >= limit { return false }

	c := chars[at]
	kind := c == 64 or c == 43 or c == 63 or c == 33 or c == 42
	return kind and chars[at + 1] == 40
}

fn group_end(chars &List[Int], start, limit UInt) UInt? {
	var depth = 1

	for i in start..limit {
		c := chars[i]

		if c == 40 {
			depth += 1
		} else if c == 41 {
			depth -= 1
			if depth == 0 { return i }
		}
	}

	return null
}

fn parse_group(chars &List[Int], start, limit UInt, depth Int) ParsedAtom! {
	if depth >= MAX_NESTING { return error(invalid_input()) }

	end_idx := group_end(chars, start + 2, limit)
	if end_idx == null { return error(invalid_input()) }

	var alternatives = List[GlobSeq]()
	var nested = 0
	var alt_start = start + 2

	for i in (start + 2)..end_idx {
		c := chars[i]

		if c == 40 {
			nested += 1
		} else if c == 41 {
			nested -= 1
		} else if c == 124 and nested == 0 {
			alternatives.append(parse_sequence(chars, alt_start, i, depth + 1)?)
			alt_start = i + 1
		}
	}

	alternatives.append(parse_sequence(chars, alt_start, end_idx, depth + 1)?)
	return ok(ParsedAtom(
		atom: GlobAtom(
			kind: AtomKind.Group, group_kind: group_kind_of(chars[start]),
			alternatives: alternatives
		),
		used: end_idx + 1 - start,
	))
}

fn parse_atom(chars &List[Int], start, limit UInt, depth Int) ParsedAtom! {
	if is_group_start(chars, start, limit) {
		return parse_group(chars, start, limit, depth)
	}

	c := chars[start]
	if c == 91 { return parse_class(chars, start, limit) }
	if c == 42 { return ok(ParsedAtom(atom: GlobAtom(kind: AtomKind.Star), used: 1)) }
	if c == 63 { return ok(ParsedAtom(atom: GlobAtom(kind: AtomKind.Any), used: 1)) }

	if c == 92 {
		if start + 1 >= limit { return error(invalid_input()) }
		return ok(ParsedAtom(
			atom: GlobAtom(kind: AtomKind.Literal, literal: chars[start + 1]), used: 2
		))
	}

	return ok(ParsedAtom(atom: GlobAtom(kind: AtomKind.Literal, literal: c), used: 1))
}

export fn parse_sequence(chars &List[Int], start, end_idx UInt, depth Int) GlobSeq! {
	var atoms = List[GlobAtom]()
	var at UInt = start

	while at < end_idx {
		parsed := parse_atom(chars, at, end_idx, depth)?
		at += parsed.used
		atoms.append(parsed.atom)
	}

	return ok(GlobSeq(atoms: atoms))
}

// ---- UTF-8 decoder matching path_glob.c ----

fn utf8_width(lead UInt8) UInt {
	if lead >= 0xF0 { return 4 }
	if lead >= 0xE0 { return 3 }
	if lead >= 0xC0 { return 2 }

	return 1
}

export fn decode_chars(text &Bytes) List[Int] {
	len := text.length()
	if len == 0 { return [] }

	var out = List[Int]()
	var i UInt = 0

	while i < len {
		lead := text[i]
		width := utf8_width(lead)

		if width == 1 {
			out.append(lead.to_int())
			i += 1
			continue
		}

		mask := 0xFF >>> ((width + 1).to_int() or 0)
		var c = lead.to_int() & mask
		var valid = i + width <= len
		var k UInt = 1

		while valid and k < width {
			b := text[i + k]
			valid = b >= 0x80 and b <= 0xBF
			c = (c << 6) | (b.to_int() & 0x3F)
			k += 1
		}

		if valid {
			out.append(c)
			i += width
		} else {
			out.append(0xFFFD)
			i += 1
		}
	}

	return out
}
