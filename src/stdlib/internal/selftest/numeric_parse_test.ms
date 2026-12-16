import expect_equal, expect_true from "@std/test/test.ms"

test "float parse retains invalid overflow and special value behavior" {
	for text in ["", "bad", "1x", "1e9999", "-1e9999"] {
		expect_equal(text.parse_float(), null)?
	}
	for text in ["0", "-0", "1.25", "1e-9999", "NaN", "Infinity", "-Infinity"] {
		expect_true(text.parse_float() != null)?
	}
}
