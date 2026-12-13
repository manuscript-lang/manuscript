// conform: tags=testing,tier-core
// conform: phase=test

import (
	Bytes from "@std/bytes.ms",
	expect_equal from "@std/test/test.ms",
)

CONST_SPACE := b' '
CONST_ESC UInt8 := b'\x1b'

fn classify(b UInt8) String {
	return match b {
		b' ' => "blank"
		b'\t' => "blank"
		b'\n' => "eol"
		b'\'' => "quote"
		b'\\' => "slash"
		b'\0' => "nul"
		b'\xff' => "max"
		_ => "other"
	}
}

test "byte literals produce UInt8 values and support escapes" {
	expect_equal(b'a', 97)?
	expect_equal(b'0', 48)?
	expect_equal(b' ', 32)?
	expect_equal(b'\n', 10)?
	expect_equal(b'\r', 13)?
	expect_equal(b'\t', 9)?
	expect_equal(b'\0', 0)?
	expect_equal(b'\\', 92)?
	expect_equal(b'\'', 39)?
	expect_equal(b'\x1b', 27)?
	expect_equal(b'\x00', 0)?
	expect_equal(b'\xff', 255)?
	expect_equal(b'\xFF', 255)?
	expect_equal(CONST_SPACE, 32)?
	expect_equal(CONST_ESC, 27)?
	expect_equal(f"{b'A'}", "65")?

	raw := Bytes([b'h', b'i', b'!'])
	expect_equal(raw.decode_utf8() or "", "hi!")?

	v := Simd[UInt8, 4](fill: b'x')
	expect_equal(v.lane(0), 120)?
}

test "byte literals work in match patterns and ranges" {
	expect_equal(classify(b' '), "blank")?
	expect_equal(classify(b'\t'), "blank")?
	expect_equal(classify(b'\n'), "eol")?
	expect_equal(classify(b'\''), "quote")?
	expect_equal(classify(b'\\'), "slash")?
	expect_equal(classify(b'\0'), "nul")?
	expect_equal(classify(b'\xff'), "max")?
	expect_equal(classify(b'z'), "other")?

	sample := "a1b2c3".view_bytes()
	var digits = 0
	for i in 0..sample.length() {
		if sample[i] >= b'0' and sample[i] <= b'9' { digits += 1 }
	}
	expect_equal(digits, 3)?
}
