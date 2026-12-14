import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	rotate_right, wrapping_add from "@std/math/bits.ms",
)

MESSAGE_WORDS UInt := 16
STATE_WORDS UInt := 8
ROUND_STEPS UInt := 8
SCHEDULE_ROWS UInt := 10
BLAKE2B_ROUNDS UInt := 12
BLAKE2S_ROUNDS UInt := 10
U32_MASK Int := 0xFFFFFFFF

// The state word at `lane` of the column (steps 0-3) or diagonal (steps 4-7) mixed at
// `step`.
fn mix_index(step, lane UInt) UInt {
	shift UInt := if step < 4 { 0 } else { 1 }
	return lane * 4 + (step + lane * shift) % 4
}

// One BLAKE2b mixing step on the state words of `step` with message words `x` and `y`.
fn mix64(var v &List[Int], step UInt, x, y Int) Void {
	ia := mix_index(step, 0)
	ib := mix_index(step, 1)
	ic := mix_index(step, 2)
	id := mix_index(step, 3)
	var va = v[ia]
	var vb = v[ib]
	var vc = v[ic]
	var vd = v[id]
	va = wrapping_add(wrapping_add(va, vb), x)
	vd = rotate_right(vd ^ va, 32)
	vc = wrapping_add(vc, vd)
	vb = rotate_right(vb ^ vc, 24)
	va = wrapping_add(wrapping_add(va, vb), y)
	vd = rotate_right(vd ^ va, 16)
	vc = wrapping_add(vc, vd)
	vb = rotate_right(vb ^ vc, 63)
	v.set(ia, va)
	v.set(ib, vb)
	v.set(ic, vc)
	v.set(id, vd)
}

// One BLAKE2s mixing step.
fn mix32(var v &List[Int], step UInt, x, y Int) Void {
	ia := mix_index(step, 0)
	ib := mix_index(step, 1)
	ic := mix_index(step, 2)
	id := mix_index(step, 3)
	var va = v[ia]
	var vb = v[ib]
	var vc = v[ic]
	var vd = v[id]
	va = (va + vb + x) & U32_MASK
	vd = rotr32(vd ^ va, 16)
	vc = (vc + vd) & U32_MASK
	vb = rotr32(vb ^ vc, 12)
	va = (va + vb + y) & U32_MASK
	vd = rotr32(vd ^ va, 8)
	vc = (vc + vd) & U32_MASK
	vb = rotr32(vb ^ vc, 7)
	v.set(ia, va)
	v.set(ib, vb)
	v.set(ic, vc)
	v.set(id, vd)
}

// Folds the working state `v` into the chaining value `h`.
fn fold(var h &List[Int], v &List[Int]) Void {
	for index in 0..STATE_WORDS {
		h.set(index, h[index] ^ v[index] ^ v[index + STATE_WORDS])
	}
}

// The first `length` bytes of `h`, each word little-endian `width` bytes wide.
fn digest(h &List[Int], length, width UInt) Bytes {
	var out = BytesBuilder()
	out.reserve(length)

	for index in 0..length {
		w := h[index / width]
		out.append(
			(
				(w >>> ((8 * (index % width)).to_int() or 0)) & 255
			).to_uint8_wrapping()
		)
	}

	return out.build()
}

// Loads the working state `v` from chaining value `h` and initial vector `iv`.
fn load_state(var v &List[Int], h, iv &List[Int]) Void {
	for index in 0..STATE_WORDS {
		v[index] = h[index]
		v[index + STATE_WORDS] = iv[index]
	}
}

// One BLAKE2b compression of message words `m` with `counted` bytes so far.
fn compress64(var h, v &List[Int], counted UInt, m &List[Int], last Bool) Void {
	load_state(v, h, IV64)
	v[12] = v[12] ^ (counted.to_int() or 0)
	if last { v[14] = v[14] ^ (-1) }

	for round in 0..BLAKE2B_ROUNDS {
		s := SIGMA[round % SCHEDULE_ROWS]
		for step in 0..ROUND_STEPS {
			mix64(v, step, m[s[2 * step]], m[s[2 * step + 1]])
		}
	}

	fold(h, v)
}

// One BLAKE2s compression.
fn compress32(var h, v &List[Int], counted UInt, m &List[Int], last Bool) Void {
	load_state(v, h, IV32)

	signed_count := counted.to_int() or 0
	v[12] = v[12] ^ (signed_count & U32_MASK)
	v[13] = v[13] ^ (signed_count >>> 32)
	if last { v[14] = v[14] ^ U32_MASK }

	for round in 0..BLAKE2S_ROUNDS {
		s := SIGMA[round]
		for step in 0..ROUND_STEPS {
			mix32(v, step, m[s[2 * step]], m[s[2 * step + 1]])
		}
	}

	fold(h, v)
}

// Reads one little-endian `width`-byte word from `src[start..]` with zero padding past
// `src.length()`.
fn load_le_word(src &Bytes, start, width UInt) Int {
	len := src.length()
	var word = 0
	var shift = 0

	for i in 0..width {
		at := start + i
		if at < len {
			word = word | (src[at].to_int() << shift)
		}
		shift += 8
	}

	return word
}

// Fills `m` with `MESSAGE_WORDS` little-endian words of width `width` from
// `src[base..]`.
fn fill_words(var m &List[Int], src &Bytes, base, width UInt) Void {
	for index in 0..MESSAGE_WORDS {
		m[index] = load_le_word(src, base + index * width, width)
	}
}

IV64 List[Int] := [
	7640891576956012808, -4942790177534073029, 4354685564936845355,
	-6534734903238641935, 5840696475078001361, -7276294671716946913,
	2270897969802886507, 6620516959819538809
]
IV32 List[Int] := [
	1779033703, 3144134277, 1013904242, 2773480762, 1359893119, 2600822924, 528734635,
	1541459225
]

/*
Returns the BLAKE2b digest (RFC 7693) of `data`, `length` bytes long (default 64), keyed when `key` is not empty.
`length` must be 1 through 64 and `key` at most 64 bytes, or the call faults.
`blake2b("abc".to_bytes())` begins with the bytes ba80a53f981c4d0d.
*/
export fn blake2b(data &Bytes, key &Bytes = Bytes(), length UInt = 64) Bytes {
	check(length, key, 64)

	var h = IV64.clone()
	h[0] = h[0] ^ parameter_word(key.length(), length)

	var v = [0].repeated(16)
	var m = [0].repeated(16)
	var offset UInt = 0

	if not key.is_empty() {
		fill_words(m, key, 0, 8)

		last := data.is_empty()
		compress64(h, v, 128, m, last)
		if last { return digest(h, length, 8) }

		offset = 128
	}

	if data.is_empty() {
		compress64(h, v, 0, m, true)
		return digest(h, length, 8)
	}

	blocks := (data.length() + 127) / 128

	for block in 0..blocks {
		last := block == blocks - 1
		counted := if last { offset + data.length() } else { offset + (block + 1) * 128 }
		fill_words(m, data, block * 128, 8)
		compress64(h, v, counted, m, last)
	}

	return digest(h, length, 8)
}

// The first parameter word: digest length, key length, fanout 1 and depth 1.
fn parameter_word(key_length, length UInt) Int {
	return 16842752 + ((key_length * 256 + length).to_int() or 0)
}

// Rotates a 32-bit word toward the low end.
fn rotr32(value, count Int) Int {
	return ((value >>> count) | (value << (32 - count))) & U32_MASK
}

/*
Returns the BLAKE2s digest (RFC 7693) of `data`, `length` bytes long (default 32), keyed when `key` is not empty.
`length` must be 1 through 32 and `key` at most 32 bytes, or the call faults.
`blake2s("abc".to_bytes())` begins with the bytes 508c5e8c327c14e2.
*/
export fn blake2s(data &Bytes, key &Bytes = Bytes(), length UInt = 32) Bytes {
	check(length, key, 32)

	var h = IV32.clone()
	h[0] = h[0] ^ parameter_word(key.length(), length)

	var v = [0].repeated(16)
	var m = [0].repeated(16)
	var offset UInt = 0

	if not key.is_empty() {
		fill_words(m, key, 0, 4)

		last := data.is_empty()
		compress32(h, v, 64, m, last)
		if last { return digest(h, length, 4) }

		offset = 64
	}

	if data.is_empty() {
		compress32(h, v, 0, m, true)
		return digest(h, length, 4)
	}

	blocks := (data.length() + 63) / 64

	for block in 0..blocks {
		last := block == blocks - 1
		counted := if last { offset + data.length() } else { offset + (block + 1) * 64 }
		fill_words(m, data, block * 64, 4)
		compress32(h, v, counted, m, last)
	}

	return digest(h, length, 4)
}

// Message word schedule shared by BLAKE2b (12 rounds, rows 0-9 then 0-1 again) and
// BLAKE2s (10 rounds).
SIGMA List[List[UInt]] := [
	[0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
	[14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3],
	[11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4],
	[7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8],
	[9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13],
	[2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9],
	[12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11],
	[13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10],
	[6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5],
	[10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0]
]

fn check(length UInt, key &Bytes, max UInt) Void {
	if length < 1 or length > max {
		panic(f"blake2: digest length must be 1 through {max}")
	}
	if key.length() > max {
		panic(f"blake2: key must be at most {max} bytes")
	}
}
