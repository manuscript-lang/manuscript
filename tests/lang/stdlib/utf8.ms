// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Utf8Error, Utf8Scalar, decode_first, decode_last, is_valid from "@std/data/utf8.ms",
	from_scalars from "@std/string.ms",
	expect_contains,
	expect_equal,
	expect_error,
	expect_fault,
	expect_ok from "@std/test/test.ms",
)

test "UTF8 validity checks the complete buffer without replacement" {
	for data in [Bytes([]), "aé🙂e\u{301}\u{0}".to_bytes(), Bytes([239, 191, 189])] {
		expect_equal(is_valid(data), true)?
	}
	for data in [
		Bytes([97, 255]), Bytes([194]), Bytes([128]), Bytes([192, 128]),
		Bytes([237, 160, 128]), Bytes([244, 144, 128, 128])
	] {
		expect_equal(is_valid(data), false)?
	}
}

fn expect_scalar(actual Utf8Scalar!Utf8Error, value, width UInt) Void! {
	decoded := expect_ok(actual.clone())?
	expect_equal(decoded.scalar, value.to_int() or 0)?
	return expect_equal(decoded.width, width)
}

test "UTF8 decodes exact scalar boundaries and widths" {
	values := [0, 127, 128, 2047, 2048, 55295, 57344, 65533, 65535, 65536, 1114111]
	widths := [1, 1, 2, 2, 3, 3, 3, 3, 3, 4, 4]

	for index in 0..values.length() {
		bytes := expect_ok(from_scalars([values[index]]))?
		expect_scalar(
			decode_first(bytes.to_bytes()), values[index].to_uint64() or 0,
			widths[index].to_uint64() or 0
		)?
		expect_scalar(
			decode_last(bytes.to_bytes()), values[index].to_uint64() or 0,
			widths[index].to_uint64() or 0
		)?
	}
}

test "UTF8 offsets count bytes and leave adjacent malformed bytes alone" {
	data := "aé🙂e\u{301}".to_bytes()
	expect_scalar(decode_first(data, 1), 233, 2)?
	expect_scalar(decode_first(data, 3), 128578, 4)?
	expect_scalar(decode_last(data, 3), 233, 2)?
	expect_scalar(decode_last(data, 7), 128578, 4)?
	expect_scalar(decode_last(data, null), 769, 2)?
	expect_scalar(decode_first(Bytes([97, 255])), 97, 1)?
	expect_scalar(decode_first(Bytes([97, 226, 130])), 97, 1)?
	expect_scalar(decode_first(Bytes([194, 162, 255])), 162, 2)?
	expect_scalar(decode_last(Bytes([255, 194, 162])), 162, 2)?
	expect_scalar(decode_last("🙂é".to_bytes()), 233, 2)?
	expect_scalar(decode_first(Bytes([239, 191, 189])), 65533, 3)?
}

test "UTF8 distinguishes incomplete prefixes from malformed encodings" {
	for data in [Bytes([]), Bytes([194]), Bytes([226, 130]), Bytes([240, 144, 128])] {
		(expect_equal(expect_error(decode_first(data))?, Utf8Error.Incomplete)?)
		(expect_equal(expect_error(decode_last(data))?, Utf8Error.Incomplete)?)
	}

	for data in [
		Bytes([128]), Bytes([192, 128]), Bytes([193, 191]), Bytes([224, 128]),
		Bytes([237, 160, 128]), Bytes([244, 144]), Bytes([245, 128, 128, 128]),
		Bytes([255])
	] {
		(expect_equal(expect_error(decode_first(data))?, Utf8Error.InvalidData)?)
		(expect_equal(expect_error(decode_last(data))?, Utf8Error.InvalidData)?)
	}

	(
		expect_equal(
			expect_error(decode_last(Bytes([194, 162, 128])))?, Utf8Error.InvalidData
		)?
	)
	(
		expect_equal(
			expect_error(decode_first("🙂".to_bytes(), 1))?, Utf8Error.InvalidData
		)?
	)
	(expect_equal(expect_error(decode_last("🙂".to_bytes(), 3))?, Utf8Error.Incomplete)?)
	(
		expect_equal(
			expect_error(decode_last(Bytes([255, 226, 130])))?, Utf8Error.Incomplete
		)?
	)
	(
		expect_equal(
			expect_error(decode_first(Bytes([240, 128, 128, 128])))?,
			Utf8Error.InvalidData
		)?
	)
}

test "UTF8 rejects invalid offsets without negative index wrapping" {
	data := "é".to_bytes()
	offset_list List[UInt] := [3, 9223372036854775807]

	for offset in offset_list {
		first_fault := () => {
			_ignored := decode_first(data, offset)
		}
		last_fault := () => {
			_ignored := decode_last(data, offset)
		}
		(
			expect_contains(
				expect_ok(expect_fault(first_fault))?, "utf8.decode_first: at"
			)?
		)
		(
			expect_contains(
				expect_ok(expect_fault(last_fault))?, "utf8.decode_last: end"
			)?
		)
	}

	(
		expect_equal(
			expect_error(decode_first(data, data.length()))?, Utf8Error.Incomplete
		)?
	)
	(expect_equal(expect_error(decode_last(data, 0))?, Utf8Error.Incomplete)?)
}

test "UTF8 supports forward and reverse walks without normalization" {
	data := "é🙂e\u{301}\u{0}".to_bytes()
	var forward = List[Int]()
	var position UInt = 0

	while position < data.length() {
		decoded := expect_ok(decode_first(data, position))?
		forward.append(decoded.scalar)
		position += decoded.width
	}

	expect_equal(forward, [233, 128578, 101, 769, 0])?

	var backward = List[Int]()

	while position > 0 {
		decoded := expect_ok(decode_last(data, position))?
		backward.append(decoded.scalar)
		position -= decoded.width
	}

	expect_equal(backward, [0, 769, 101, 128578, 233])?

	first := decode_first
	last := decode_last
	expect_scalar(first(data, 0), 233, 2)?
	expect_scalar(last(data, null), 0, 1)?
}

test "UTF8 selects a bounded prefix or suffix in large inputs" {
	fill := "x".repeat(262144)
	data := "🙂".concat(fill).concat("é").to_bytes()
	expect_scalar(decode_first(data), 128578, 4)?
	expect_scalar(decode_last(data), 233, 2)?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
