// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Crc32 from "@std/data/checksum.ms",
	hex_encode from "@std/data/encoding.ms",
	encode_png from "@std/image/png.ms",
	expect_equal from "@std/test/test.ms",
)

test "PNG checksum segments preserve standard CRC vectors" {
	var sum = Crc32()
	sum.update("1234".view_bytes())
	sum.update(Bytes())
	sum.update("56789".view_bytes())
	expect_equal(sum.value(), 3421780262)?

	var end = Crc32()
	end.update("IEND".view_bytes())
	end.update(Bytes())
	expect_equal(end.value(), 2923585666)?
}

test "PNG encoder preserves canonical one pixel grayscale bytes" {
	pixels List[UInt8] := [0]
	encoded := encode_png(1, 1, 1, pixels)?
	expect_equal(
		hex_encode(encoded),
		"89504e470d0a1a0a0000000d49484452000000010000000108000000003a7e9b550000000a49444154789c636000000002000148afa4710000000049454e44ae426082",
	)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
