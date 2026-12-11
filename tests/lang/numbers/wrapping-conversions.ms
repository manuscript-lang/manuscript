// conform: tags=numbers,tier-stdlib
// conform: phase=test
// `to_<width>_wrapping()` keeps the low bits instead of returning null when the value is out of range.
import expect_equal from "@std/test/test.ms"

test "Int wraps to every narrower width" {
	big := 300
	minus := -1
	expect_equal(f"{big.to_uint8_wrapping()} {minus.to_uint8_wrapping()}", "44 255")?
	expect_equal(f"{big.to_int8_wrapping()} {(200).to_int8_wrapping()} {big.to_int16_wrapping()}", "44 -56 300")?
	expect_equal(f"{minus.to_uint16_wrapping()} {minus.to_uint32_wrapping()} {minus.to_int32_wrapping()}", "65535 4294967295 -1")?
	expect_equal(f"{minus.to_uint64_wrapping()}", "18446744073709551615")?
}

test "UInt64 wraps to signed and narrower widths" {
	top := (-1).to_uint64_wrapping()
	expect_equal(f"{top.to_int_wrapping()} {top.to_uint8_wrapping()} {top.to_uint32_wrapping()}", "-1 255 4294967295")?
}

test "values in range keep their value" {
	expect_equal(f"{(65).to_uint8_wrapping()}", "65")?
}
