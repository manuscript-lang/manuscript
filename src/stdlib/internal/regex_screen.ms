// Pattern dialect screening: rejects PCRE2 syntax the engine's dialect excludes
// (lookaround, recursion, back-references, verbs, callouts) before compiling, and maps
// engine error offsets to source columns.

import Bytes from "@std/bytes.ms"

export type ScreenRes {
	why String
	at, next UInt
}

fn clean(next UInt) ScreenRes {
	return ScreenRes(why: "", at: 0, next: next)
}

fn flaw(move why String, at UInt) ScreenRes {
	return ScreenRes(why: why, at: at, next: at)
}

fn byte_at(pat Bytes, i UInt) Int {
	if i < pat.length() { return pat.get(i).to_int() }
	return -1
}

export fn column_of(pat Bytes, offset UInt) UInt {
	var col UInt = 1
	limit := if offset < pat.length() { offset } else { pat.length() }

	for i in 0..limit {
		b := pat.get(i).to_int()

		if b == 10 {
			col = 1
		} else if (b & 0xC0) != 0x80 {
			col += 1
		}
	}

	return col
}

fn is_digit(c Int) Bool {
	return c >= 48 and c <= 57
}

fn is_hex(c Int) Bool {
	return is_digit(c) or (c >= 97 and c <= 102) or (c >= 65 and c <= 70)
}

fn hex_escape_ok(pat Bytes, i UInt) Bool {
	n := pat.length()

	if byte_at(pat, i + 2) == 123 {
		var j UInt = i + 3
		while j < n and is_hex(pat.get(j).to_int()) { j += 1 }
		return j > i + 3 and byte_at(pat, j) == 125
	}

	return is_hex(byte_at(pat, i + 2))
}

fn bad_hex_escape(pat Bytes, i UInt) Bool {
	return byte_at(pat, i + 1) == 120 and not hex_escape_ok(pat, i)
}

fn skip_posix_class(pat Bytes, start UInt) UInt {
	n := pat.length()
	q := pat.get(start + 1)
	var j UInt = start + 2
	while j + 1 < n and not (pat.get(j) == q and pat.get(j + 1) == 93) { j += 1 }
	return j + 2
}

// Offset past a `[` inside a class: a POSIX class `[:...:]` is skipped whole.
fn skip_bracket(pat Bytes, j UInt) UInt {
	nx := byte_at(pat, j + 1)
	if nx == 58 or nx == 46 or nx == 61 { return skip_posix_class(pat, j) }

	return j + 1
}

// How far past the `[` at `at` a leading `^` and a literal `]` extend the class.
fn class_lead(pat Bytes, at UInt) UInt {
	var k UInt = at
	if byte_at(pat, k + 1) == 94 { k += 1 }
	if byte_at(pat, k + 1) == 93 { k += 1 }
	return k - at
}

fn screen_class(pat Bytes, start UInt) ScreenRes {
	n := pat.length()
	var j UInt = start + 1 + class_lead(pat, start)

	while j < n and pat.get(j) != 93 {
		b := pat.get(j).to_int()

		if b == 92 {
			if bad_hex_escape(pat, j) { return flaw("invalid hexadecimal escape", j) }

			j += 2
		} else if b == 91 {
			j = skip_bracket(pat, j)
		} else {
			j += 1
		}
	}

	return clean(j + 1)
}

fn refused_look(e, f Int) String {
	if e == 61 or e == 33 { return "lookahead is not supported" }
	if e == 60 and (f == 61 or f == 33) { return "lookbehind is not supported" }

	return ""
}

fn is_recursion(e, f Int) Bool {
	return (e == 82 or e == 38 or is_digit(e) or ((e == 43 or e == 45) and is_digit(f)))
}

fn refused_call(e, f Int) String {
	if is_recursion(e, f) { return "recursion and subroutine calls are not supported" }
	if e == 80 and (f == 62 or f == 61) {
		return "back-references and subroutine calls are not supported"
	}

	return ""
}

fn refused_group(e, f Int) String {
	look := refused_look(e, f)
	if look != "" { return look }

	call := refused_call(e, f)
	if call != "" { return call }
	if e == 40 { return "conditional groups are not supported" }
	if e == 67 { return "callouts are not supported" }

	return ""
}

fn is_flag_byte(c Int) Bool {
	return (
		c == 105 or c == 109 or c == 115 or c == 120 or c == 85 or c == 117 or c == 82
	)
}

fn flag_flaw(pat Bytes, open UInt) ScreenRes {
	n := pat.length()
	var seen = [false].repeated(256)
	var negated = false
	var j UInt = open + 2

	while j < n {
		c := pat.get(j).to_int()
		cu := pat.get(j).to_uint64()
		if c == 41 or c == 58 { return clean(open + 1) }

		if c == 45 {
			if negated { return flaw("flag negation operator repeated", j) }

			negated = true
		} else if is_flag_byte(c) {
			if seen[cu] { return flaw("duplicate flag", j) }

			seen[cu] = true
		} else {
			return clean(open + 1)
		}

		j += 1
	}

	return clean(open + 1)
}

// Screens the `(?` group at `start`: refused constructs, repeated flags, and `(?#...)`
// comments (skipped whole).
fn screen_extended(pat Bytes, start UInt) ScreenRes {
	e := byte_at(pat, start + 2)
	why := refused_group(e, byte_at(pat, start + 3))
	if why != "" { return flaw(why, start) }

	bad := flag_flaw(pat, start)
	if bad.why != "" { return bad }
	if e != 35 { return clean(start + 1) }

	var k UInt = start + 3
	while k < pat.length() and pat.get(k) != 41 { k += 1 }
	return clean(k)
}

fn screen_group(pat Bytes, start UInt) ScreenRes {
	d := byte_at(pat, start + 1)
	if d == 42 { return flaw("verbs are not supported", start) }
	if d == 63 { return screen_extended(pat, start) }

	return clean(start + 1)
}

// Offset past the `\Q...\E` quotation whose body starts at `from`.
fn skip_quoted(pat Bytes, from UInt) UInt {
	n := pat.length()
	var i UInt = from
	while i < n and not (byte_at(pat, i) == 92 and byte_at(pat, i + 1) == 69) { i += 1 }
	return i + 2
}

fn screen_escape(pat Bytes, i UInt) ScreenRes {
	d := byte_at(pat, i + 1)
	if d == 81 { return clean(skip_quoted(pat, i + 2)) }
	if d == 103 or d == 107 {
		return flaw("back-references and subroutine calls are not supported", i)
	}
	if bad_hex_escape(pat, i) { return flaw("invalid hexadecimal escape", i) }

	return clean(i + 2)
}

fn screen_item(pat Bytes, i UInt, b Int) ScreenRes {
	if b == 92 { return screen_escape(pat, i) }
	if b == 91 { return screen_class(pat, i) }

	return screen_group(pat, i)
}

export fn screen_pattern(pat Bytes) ScreenRes {
	n := pat.length()
	var i UInt = 0

	while i < n {
		b := pat.get(i).to_int()

		if b != 92 and b != 91 and b != 40 {
			i += 1
			continue
		}

		res := screen_item(pat, i, b)
		if res.why != "" { return res }

		i = res.next
	}

	return clean(i)
}

export fn unclosed_group(pat Bytes) UInt {
	n := pat.length()
	var stack List[UInt] = []
	var in_class = false
	var at UInt = 0

	while at < n {
		b := pat.get(at).to_int()

		if b == 92 {
			at += 2
			continue
		} else if in_class {
			in_class = b != 93
		} else if b == 91 {
			in_class = true
			at += class_lead(pat, at)
		} else if b == 40 {
			stack.append(at)
		} else if b == 41 and not stack.is_empty() {
			void stack.pop()
		}

		at += 1
	}

	if stack.is_empty() { return 0 }

	return stack[stack.length() - 1]
}

export fn unclosed_class(pat Bytes) UInt {
	n := pat.length()
	var open UInt = 0
	var in_class = false
	var at UInt = 0

	while at < n {
		b := pat.get(at).to_int()

		if b == 92 {
			at += 2
			continue
		} else if not in_class and b == 91 {
			in_class = true
			open = at
		} else if (
			in_class and b == 93 and at > open + 1
			and not (at == open + 2 and pat.get(open + 1) == 94)
		) {
			in_class = false
		}

		at += 1
	}

	return open
}

// Offset of the name in a `(?P<name>` or `(?<name>` group header at `at`, or 0.
fn group_name_start(pat Bytes, at UInt) UInt {
	if byte_at(pat, at) != 40 or byte_at(pat, at + 1) != 63 { return 0 }

	c := byte_at(pat, at + 2)
	d := byte_at(pat, at + 3)
	if c == 80 and d == 60 { return at + 4 }
	if c == 60 and d != 61 and d != 33 { return at + 3 }

	return 0
}

fn has_name(seen List[Bytes], cur Bytes) Bool {
	for prev in seen {
		if prev == cur { return true }
	}
	return false
}

export fn duplicate_name(pat Bytes) UInt {
	n := pat.length()
	var seen List[Bytes] = []
	var at UInt = 0

	while at + 3 < n {
		if pat.get(at) == 92 {
			at += 2
			continue
		}

		name := group_name_start(pat, at)

		if name == 0 {
			at += 1
			continue
		}

		var end UInt = name
		while end < n and pat.get(end) != 62 { end += 1 }

		cur := pat.view(name, end)
		if has_name(seen, cur) { return name }

		seen.append(cur.clone())
		at += 1
	}

	return 0
}
