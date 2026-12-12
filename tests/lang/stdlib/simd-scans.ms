// conform: tags=testing,tier-stdlib
// conform: phase=test
// conform: origin=byte scans that read a Simd[UInt8, 32] at a time: every offset around the 32-byte steps and the tail
import (
	Bytes from "@std/bytes.ms",
	BitSet from "@std/collections/bitset.ms",
	ascii_decode, latin1_encode from "@std/data/encoding.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	quote_text from "@std/data/quote.ms",
	is_valid from "@std/data/utf8.ms",
	expect_contains,
	expect_equal,
	expect_false,
	expect_fault,
	expect_ok,
	expect_true from "@std/test/test.ms",
)

fn rep(text &String, count Int) String {
	return text.repeat(count.to_uint64() or 0)
}

test "byte loads and lane shifts and masks" {
	data := "abcdefghijklmnopqrstuvwxyz012345".to_bytes()
	lanes Simd[UInt8, 16] := data.load(16)
	expect_equal(lanes.lane(0), 113)?
	expect_equal(lanes.equal_lanes(Simd[UInt8, 16](fill: 113)).bitmask(), 1)?
	expect_equal(lanes.less_lanes(Simd[UInt8, 16](fill: 116)).bitmask(), 64519)?

	tail Simd[UInt8, 4] := data.load(28)
	expect_equal(tail.lane(3), 53)?

	wide := Simd[Int, 4](fill: 1).shift_left(63)
	expect_equal(wide.lane(0), -9223372036854775808)?
	expect_equal(wide.shift_right(63).lane(0), -1)?
	expect_equal(Simd[UInt64, 2](fill: 1).shift_left(63).shift_right(63).lane(1), 1)?
	expect_equal(Simd[UInt8, 4](fill: 200).shift_left(1).lane(0), 144)?
	expect_equal(Simd[UInt8, 4](fill: 200).shift_right(3).lane(0), 25)?
	expect_equal(Simd[Int8, 4](fill: -64).shift_right(2).lane(0), -16)?
	expect_equal(Simd[Int16, 4](fill: -1).shift_right(70).lane(0), -1)?
	expect_equal(Simd[UInt32, 4](fill: 7).shift_left(32).lane(0), 0)?
	expect_equal(Simd[UInt16, 4](fill: 9).shift_right(0).lane(2), 9)?
	expect_equal(Simd[Bool, 64](fill: true).bitmask(), -1)?
	expect_equal(Simd[Bool, 2](fill: false).bitmask(), 0)?
}

test "utf8 validity and ascii checks see a bad byte at every offset" {
	for length in 0..100 {
		text := rep("a", length)
		expect_true(is_valid(text.to_bytes()))?
		expect_equal(ascii_decode(text.to_bytes()).get(), text)?

		for at in 0..length {
			head := rep("a", at).to_bytes()
			tail := rep("a", length - at - 1).to_bytes()
			expect_false(is_valid(head.concat(Bytes([255])).concat(tail)))?
			expect_true(is_valid(head.concat("é".to_bytes()).concat(tail)))?
			expect_equal(
				ascii_decode(head.concat("é".to_bytes()).concat(tail)).is_error(), true
			)?
		}
	}
}

test "json strings stop at a quote, backslash or control byte at every offset" {
	for length in 0..80 {
		for at in 0..length + 1 {
			head := rep("a", at)
			tail := rep("b", length - at)

			for escape in ["\\n", "\\\\", "\\\"", "\\u0041"] {
				value := parse[String]("\"" + head + escape + tail + "\"").get()

				expected := match escape {
					"\\n" => "\n"
					"\\\\" => "\\"
					"\\\"" => "\""
					_ => "A"
				}

				expect_equal(value, head + expected + tail)?
			}

			expect_equal(
				parse[String]("\"" + head + "\u{1}" + tail + "\"").is_error(), true
			)?
		}
	}
}

type EscapeCase {
	text, written String
	c1, html_safe Bool
}

test "quoting finds every character that needs an escape at every offset" {
	cases := [
		EscapeCase("\"", "\\\"", false, false), EscapeCase("\\", "\\\\", false, false),
		EscapeCase("\n", "\\n", false, false),
		EscapeCase("\u{1}", "\\u0001", false, false),
		EscapeCase("\u{7f}", "\\u007f", false, false),
		EscapeCase("<", "\\u003c", false, true),
		EscapeCase(">", "\\u003e", false, true),
		EscapeCase("&", "\\u0026", false, true),
		EscapeCase("\u{2028}", "\\u2028", false, true),
		EscapeCase("\u{2029}", "\\u2029", false, true),
		EscapeCase("\u{85}", "\\u0085", true, false), EscapeCase("é", "é", true, true),
		EscapeCase("\u{2027}", "\u{2027}", false, true),
		EscapeCase("<", "<", true, false)
	]

	for length in 0..70 {
		for at in 0..length + 1 {
			head := rep("a", at)
			tail := rep("b", length - at)

			for entry in cases {
				got := quote_text(head + entry.text + tail, entry.c1, entry.html_safe)
				expect_equal(got, "\"" + head + entry.written + tail + "\"")?
			}
		}
	}
}

test "json writing escapes at every offset" {
	for length in 0..70 {
		for at in 0..length + 1 {
			head := rep("a", at)
			tail := rep("b", length - at)

			for entry in [
				["\"", "\\\""], ["\n", "\\n"], ["\\", "\\\\"], ["\u{1f}", "\\u001f"],
				["\u{7f}", "\u{7f}"]
			] {
				text := head + entry[0] + tail
				expect_equal(
					stringify(text).get(), "\"" + head + entry[1] + tail + "\""
				)?
			}
		}
	}
}

test "bitset relations scan whole vectors and the tail" {
	for words in 0..13 {
		var left = BitSet()
		var right = BitSet()

		for word in 0..words {
			void left.add((word * 64 + 3).to_uint64() or 0)
			void right.add((word * 64 + 4).to_uint64() or 0)
		}

		expect_equal(left.is_empty(), words == 0)?
		expect_equal(left.is_disjoint_from(right), true)?
		expect_equal(left.is_subset_of(left.union(right)), true)?
		expect_equal(left.union(right).is_subset_of(left), words == 0)?

		for word in 0..words {
			var extra = left.clone()
			void extra.add((word * 64 + 4).to_uint64() or 0)
			expect_equal(extra.is_disjoint_from(right), false)?
			expect_equal(extra.is_subset_of(left), false)?
		}
	}
}

fn lanes_of(v Simd[Int, 8]) List[Int] {
	return [
		v.lane(0), v.lane(1), v.lane(2), v.lane(3), v.lane(4), v.lane(5), v.lane(6),
		v.lane(7)
	]
}

test "lane rotations and shuffles" {
	xs := [0, 1, 2, 3, 4, 5, 6, 7]
	ys := [10, 11, 12, 13, 14, 15, 16, 17]
	a Simd[Int, 8] := xs.load(0)
	b Simd[Int, 8] := ys.load(0)
	expect_equal(lanes_of(a.rotate_lanes(3)), [3, 4, 5, 6, 7, 0, 1, 2])?
	expect_equal(lanes_of(a.rotate_lanes(-1)), [7, 0, 1, 2, 3, 4, 5, 6])?
	expect_equal(lanes_of(a.rotate_lanes(11)), [3, 4, 5, 6, 7, 0, 1, 2])?
	for count in 0..9 {
		expect_equal(a.rotate_lanes(count).lane(0), count % 8)?
	}
	expect_equal(lanes_of(a.reverse_lanes()), [7, 6, 5, 4, 3, 2, 1, 0])?
	expect_equal(lanes_of(a.interleave_low(b)), [0, 10, 1, 11, 2, 12, 3, 13])?
	expect_equal(lanes_of(a.interleave_high(b)), [4, 14, 5, 15, 6, 16, 7, 17])?
	expect_equal(lanes_of(a.even_lanes(b)), [0, 2, 4, 6, 10, 12, 14, 16])?
	expect_equal(lanes_of(a.odd_lanes(b)), [1, 3, 5, 7, 11, 13, 15, 17])?
}

test "out of range loads and stores and negative shifts fault" {
	data := "abc".to_bytes()
	short := [1, 2, 3, 4, 5]

	load_list := () => {
		v Simd[Int, 4] := short.load(2)
		void v
	}

	load_bytes := () => {
		v Simd[UInt8, 4] := data.load(0)
		void v
	}

	var xs = [1, 2, 3, 4, 5]
	store_list := () => {
		xs.store(3, Simd[Int, 4](fill: 0))
	}
	shift := () => {
		void Simd[Int, 4](fill: 1).shift_left(-1)
	}
	expect_contains(expect_ok(expect_fault(load_list))?, "index")?
	expect_contains(expect_ok(expect_fault(load_bytes))?, "index")?
	expect_contains(expect_ok(expect_fault(store_list))?, "index")?
	expect_contains(expect_ok(expect_fault(shift))?, "shift count")?
}
