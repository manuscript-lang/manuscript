// conform: tags=testing,stdlib-yaml,stdlib-path,stdlib-jpeg,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	YamlValue, parse from "@std/data/yaml.ms",
	decode_jpeg from "@std/image/jpeg.ms",
	posix from "@std/os/path.ms",
	expect_equal, expect_error, expect_false, expect_ok,
	expect_true from "@std/test/test.ms",
)

test "YAML anchor and alias names ending in colon before quotes or flow brackets" {
	expect_equal(expect_ok(parse("&a: \"hello\""))?, YamlValue.StringValue("hello"))?

	pair := YamlValue.ArrayValue(
		[YamlValue.NumberValue("1"), YamlValue.NumberValue("2")]
	)
	expected := YamlValue.ArrayValue([pair.clone(), pair])
	expect_equal(expect_ok(parse("- &a: [1, 2]\n- *a:"))?, expected)?
}

test "extended glob groups respect backslash escapes and character classes" {
	g1 := posix("").compile_glob("@(a\\)|b)")?
	expect_true(g1.matches("a)")?)?
	expect_true(g1.matches("b")?)?
	expect_false(g1.matches("a")?)?

	g2 := posix("").compile_glob("@(a\\|b)")?
	expect_true(g2.matches("a|b")?)?
	expect_false(g2.matches("a")?)?
	expect_false(g2.matches("b")?)?

	g3 := posix("").compile_glob("@([)]|a)")?
	expect_true(g3.matches(")")?)?
	expect_true(g3.matches("a")?)?
	expect_false(g3.matches("b")?)?

	g4 := posix("").compile_glob("@([|]|a)")?
	expect_true(g4.matches("|")?)?
	expect_true(g4.matches("a")?)?
	expect_false(g4.matches("b")?)?

	g5 := posix("").compile_glob("@(a|b\\)c)")?
	expect_true(g5.matches("a")?)?
	expect_true(g5.matches("b)c")?)?
	expect_false(g5.matches("b")?)?
}

fn build_oob_progressive_jpeg() Bytes {
	// Minimal 8x8 grayscale progressive JPEG whose AC scan (ss=1, se=5) encodes
	// symbol 0x61 (r=6, size=1) at zi=1, targeting zigzag index 7 > se=5.
	var raw List[UInt8] = [
		// SOI
		0xff,
		0xd8,
		// DQT (table 0, 8-bit, 64 ones)
		0xff,
		0xdb,
		0x00,
		0x43,
		0x00,
	]
	for unused in 0..64 {
		raw.append(1)
	}

	// SOF2 (progressive, 8-bit, 8x8, 1 component id=1, 1x1, qt=0)
	raw.extend(
		[
			0xff, 0xc2, 0x00, 0x0b, 0x08, 0x00, 0x08, 0x00, 0x08, 0x01, 0x01, 0x11, 0x00
		]
	)

	// DHT DC table 0: 1-bit code 0 -> symbol 0x00
	raw.extend(
		[
			0xff, 0xc4, 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
		]
	)

	// DHT AC table 0: 1-bit code 0 -> symbol 0x61 (run=6, size=1)
	raw.extend(
		[
			0xff, 0xc4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61
		]
	)

	// SOS 1: DC scan (ss=0, se=0, ah=0, al=0) + 1 byte entropy data (0x00 -> DC diff 0)
	raw.extend([0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00])

	// SOS 2: AC scan (ss=1, se=5, ah=0, al=0) + entropy byte 0x40 (bit 0 -> 0x61, bit 1
	// -> +1)
	raw.extend([0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x05, 0x00, 0x40])

	// EOI
	raw.extend([0xff, 0xd9])
	return Bytes(raw)
}

test "progressive JPEG rejects AC coefficients placed past scan se" {
	err := expect_error(decode_jpeg(build_oob_progressive_jpeg()))?
	expect_equal(err.kind, "EBADMSG")?
}

// Builds a progressive JPEG whose AC refinement scan emits a symbol with size=2 (> 1).
fn build_bad_refine_size_jpeg() Bytes {
	var raw List[UInt8] = [0xff, 0xd8]
	raw.extend([0xff, 0xdb, 0x00, 0x43, 0x00])
	for i in 0..64 { raw.append(1) }
	raw.extend(
		[
			0xff, 0xc2, 0x00, 0x0b, 0x08, 0x00, 0x08, 0x00, 0x08, 0x01, 0x01, 0x11, 0x00
		]
	)
	raw.extend(
		[
			0xff, 0xc4, 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
		]
	)

	// DHT AC table 0: 1-bit code 0 -> symbol 0x02 (run=0, size=2 — invalid in AC
	// refinement)
	raw.extend(
		[
			0xff, 0xc4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02
		]
	)

	// SOS 1: DC scan (ss=0, se=0, ah=0, al=0)
	raw.extend([0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00])

	// SOS 2: AC refinement scan (ss=1, se=5, ah=1, al=0) + entropy byte 0x00
	raw.extend([0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x05, 0x10, 0x00])
	raw.extend([0xff, 0xd9])
	return Bytes(raw)
}

test "progressive JPEG rejects AC refinement symbol with size greater than 1" {
	err := expect_error(decode_jpeg(build_bad_refine_size_jpeg()))?
	expect_equal(err.kind, "EBADMSG")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
