// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	crc32 from "@std/data/checksum.ms",
	expect_equal from "@std/test/test.ms",
)

// A bit-at-a-time oracle deliberately independent of the production byte table.
fn reference(data &Bytes) UInt32 {
	var crc = 4294967295

	for index in 0..data.length() {
		crc = crc ^ data.get(index).to_int()

		for bit in 0..8 {
			low := crc % 2
			crc = crc >>> 1
			if low == 1 {
				crc = crc ^ 3988292384
			}
		}
	}

	return (crc ^ 4294967295).to_uint32() or 0
}

test "IEEE CRC32 known text vectors retain unsigned results" {
	expect_equal(crc32(Bytes([])).to_int(), 0)?
	expect_equal(crc32("123456789".to_bytes()).to_int(), 3421780262)?
	expect_equal(crc32("a".to_bytes()).to_int(), 3904355907)?
	expect_equal(crc32("abc".to_bytes()).to_int(), 891568578)?
	expect_equal(crc32("message digest".to_bytes()).to_int(), 538287487)?
	expect_equal(
		crc32("The quick brown fox jumps over the lazy dog".to_bytes()).to_int(),
		1095738169
	)?
}

test "IEEE CRC32 covers every binary byte and sliced inputs" {
	var builder = BytesBuilder()
	for byte in 0..256 {
		builder.append(byte.to_uint8() or 0)
	}

	data := builder.build()
	expect_equal(crc32(data).to_int(), 688229491)?
	expect_equal(crc32(Bytes([0])).to_int(), 3523407757)?
	expect_equal(crc32(Bytes([255])).to_int(), 4278190080)?

	view := data.slice(17, 241)?
	expect_equal(crc32(view), reference(view))?

	empty := data.slice(128, 128)?
	expect_equal(crc32(empty).to_int(), 0)?
	expect_equal(data.length(), 256)?
	expect_equal(data.get(17).to_int(), 17)?
}

test "IEEE CRC32 matches bit oracle across byte and length boundaries" {
	var builder = BytesBuilder()
	for index in 0..513 {
		builder.append(((index * 73 + index / 7) % 256).to_uint8() or 0)
	}

	data := builder.build()
	length_list List[UInt] := [
		1, 2, 3, 4, 7, 8, 9, 15, 16, 17, 31, 32, 33, 255, 256, 257, 512, 513
	]

	for length in length_list {
		prefix := data.slice(0, length)?
		expect_equal(crc32(prefix), reference(prefix))?
	}

	// Repeated calls do not retain state or depend on a previous input.
	expect_equal(crc32(data), crc32(data))?
	expect_equal(crc32("123456789".to_bytes()).to_int(), 3421780262)?
}

test "IEEE CRC32 appending its little endian checksum gives the standard residue" {
	data := "123456789".to_bytes()
	var builder = BytesBuilder()
	builder.append_bytes(data)
	builder.append_uint32_le(crc32(data))
	expect_equal(crc32(builder.build()).to_int(), 558161692)?
}

test "IEEE CRC32 large binary vector" {
	var builder = BytesBuilder()
	for index in 0..1048576 {
		builder.append(((index * 73 + index / 7) % 256).to_uint8() or 0)
	}

	data := builder.build()
	expect_equal(crc32(data).to_int(), 9350483)?

	// Short views use the same IEEE convention.
	expect_equal(crc32(data.slice(0, 31)?).to_int(), 2164364862)?
	expect_equal(crc32(data.slice(0, 32)?).to_int(), 48494828)?
	expect_equal(crc32(data.slice(0, 33)?).to_int(), 1203717879)?
}

test "IEEE CRC32 preserves larger unaligned views and tails" {
	var builder = BytesBuilder()
	for index in 0..16400 {
		builder.append(((index * 73 + index / 7) % 256).to_uint8() or 0)
	}

	data := builder.build()
	length_list List[UInt] := [
		16381, 16382, 16383, 16384, 16385, 16386, 16387, 16388, 16389
	]

	for length in length_list {
		offset_end UInt := 4

		for offset in 0..offset_end {
			view := data.slice(offset, offset + length)?
			expect_equal(crc32(view), reference(view))?
		}
	}
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
