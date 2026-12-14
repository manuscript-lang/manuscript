fn check_identity_and_roundtrip(a UInt8, n Int) Bool {
	same_int := n.to_int()
	same_i64 := n.to_int64()
	if same_int == 0 and same_i64 == 0 { return true }
	rt := a.to_int().to_uint8_wrapping()
	return rt == 0
}

fn check_widened_comparisons(a, b UInt8, s Int32, f Float32) Bool {
	if a.to_int() == b.to_int() { return true }
	if f.to_float() < f.to_float() { return true }
	if a.to_int() >= 128 { return true }
	if a.to_uint64() == 255 { return true }
	if s.to_int() != -1 { return true }
	if (a.to_int() & 0xC0) == 0x80 { return true }
	masked := (a.to_int() | 0x20).to_uint8_wrapping()
	return masked == 0
}

fn check_allowed(a UInt8, n Int, s Int32) Bool {
	// Out-of-range literal for UInt8:
	if a.to_int() == 300 { return true }
	// Int -> Float comparison (not lossless):
	if n.to_float() == 1.0 { return true }
	// Narrowing checked conversion:
	if n.to_uint8() == null { return true }
	// Different underlying types:
	return a.to_int() == s.to_int()
}

fn main() Void {
	if (
		check_identity_and_roundtrip(1, 3)
		or check_widened_comparisons(1, 2, 5, 1.0)
		or check_allowed(1, 3, 5)
	) {
		print("ok")
	}
}
