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

// The column or diagonal mixed at `step` of a round: indexes into the 16-word state.
fn mix_indexes(step UInt) List[UInt] {
	shift UInt := if step < 4 { 0 } else { 1 }
	return [
		step % 4, 4 + (step + shift) % 4, 8 + (step + 2 * shift) % 4,
		12 + (step + 3 * shift) % 4
	]
}

// One BLAKE2b mixing step on state words `idx` with message words `x` and `y`.
fn mix64(var v &List[Int], idx &List[UInt], x, y Int) Void {
	var va = v[idx[0]]
	var vb = v[idx[1]]
	var vc = v[idx[2]]
	var vd = v[idx[3]]
	va = wrapping_add(wrapping_add(va, vb), x)
	vd = rotate_right(vd ^ va, 32)
	vc = wrapping_add(vc, vd)
	vb = rotate_right(vb ^ vc, 24)
	va = wrapping_add(wrapping_add(va, vb), y)
	vd = rotate_right(vd ^ va, 16)
	vc = wrapping_add(vc, vd)
	vb = rotate_right(vb ^ vc, 63)
	v.set(idx[0], va)
	v.set(idx[1], vb)
	v.set(idx[2], vc)
	v.set(idx[3], vd)
}

// One BLAKE2s mixing step.
fn mix32(var v &List[Int], idx &List[UInt], x, y Int) Void {
	var va = v[idx[0]]
	var vb = v[idx[1]]
	var vc = v[idx[2]]
	var vd = v[idx[3]]
	va = (va + vb + x) & 4294967295
	vd = rotr32(vd ^ va, 16)
	vc = (vc + vd) & 4294967295
	vb = rotr32(vb ^ vc, 12)
	va = (va + vb + y) & 4294967295
	vd = rotr32(vd ^ va, 8)
	vc = (vc + vd) & 4294967295
	vb = rotr32(vb ^ vc, 7)
	v.set(idx[0], va)
	v.set(idx[1], vb)
	v.set(idx[2], vc)
	v.set(idx[3], vd)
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

// The starting state: the chaining value followed by the initial vector.
fn start_state(h, iv &List[Int]) List[Int] {
	var v = h.clone()
	for index in 0..STATE_WORDS {
		v.append(iv[index])
	}
	return v
}

// One BLAKE2b compression of message words `m` with `counted` bytes so far.
fn compress64(var h &List[Int], iv, m &List[Int], counted UInt, last Bool) Void {
	schedule := sigma()
	var v = start_state(h, iv)
	v.set(12, v[12] ^ (counted.to_int() or 0))
	if last { v.set(14, v[14] ^ (-1)) }

	for round in 0..BLAKE2B_ROUNDS {
		s := schedule[round % SCHEDULE_ROWS]
		for step in 0..ROUND_STEPS {
			mix64(v, mix_indexes(step), m[s[2 * step]], m[s[2 * step + 1]])
		}
	}

	fold(h, v)
}

// One BLAKE2s compression.
fn compress32(var h &List[Int], iv, m &List[Int], counted UInt, last Bool) Void {
	schedule := sigma()
	var v = start_state(h, iv)
	signed_count := counted.to_int() or 0
	v.set(12, v[12] ^ (signed_count & 4294967295))
	v.set(13, v[13] ^ (signed_count >>> 32))
	if last { v.set(14, v[14] ^ 4294967295) }

	for round in 0..BLAKE2S_ROUNDS {
		s := schedule[round]
		for step in 0..ROUND_STEPS {
			mix32(v, mix_indexes(step), m[s[2 * step]], m[s[2 * step + 1]])
		}
	}

	fold(h, v)
}

/*
Returns the BLAKE2b digest (RFC 7693) of `data`, `length` bytes long (default 64), keyed when `key` is not empty.
`length` must be 1 through 64 and `key` at most 64 bytes, or the call faults.
`blake2b("abc".to_bytes())` begins with the bytes ba80a53f981c4d0d.
*/
export fn blake2b(data &Bytes, key &Bytes = Bytes([]), length UInt = 64) Bytes {
	check(length, key, 64)

	iv := [
		7640891576956012808, -4942790177534073029, 4354685564936845355,
		-6534734903238641935, 5840696475078001361, -7276294671716946913,
		2270897969802886507, 6620516959819538809
	]
	var h = iv.clone()
	h.set(0, h[0] ^ parameter_word(key.length(), length))

	message := padded(key, data, 128)
	blocks := message.length() / 128
	var total = data.length()
	if not key.is_empty() { total += 128 }

	for block in 0..blocks {
		last := block == blocks - 1
		var counted = (block + 1) * 128
		if last { counted = total }

		m := (0..MESSAGE_WORDS).map(index => word(message, block * 128 + index * 8, 8))
		compress64(h, iv, m, counted, last)
	}

	return digest(h, length, 8)
}

// The first parameter word: digest length, key length, fanout 1 and depth 1.
fn parameter_word(key_length, length UInt) Int {
	return 16842752 + ((key_length * 256 + length).to_int() or 0)
}

// Rotates a 32-bit word toward the low end.
fn rotr32(value, count Int) Int {
	return ((value >>> count) | (value << (32 - count))) & 4294967295
}

/*
Returns the BLAKE2s digest (RFC 7693) of `data`, `length` bytes long (default 32), keyed when `key` is not empty.
`length` must be 1 through 32 and `key` at most 32 bytes, or the call faults.
`blake2s("abc".to_bytes())` begins with the bytes 508c5e8c327c14e2.
*/
export fn blake2s(data &Bytes, key &Bytes = Bytes([]), length UInt = 32) Bytes {
	check(length, key, 32)

	iv := [
		1779033703, 3144134277, 1013904242, 2773480762, 1359893119, 2600822924,
		528734635, 1541459225
	]
	var h = iv.clone()
	h.set(0, h[0] ^ parameter_word(key.length(), length))

	message := padded(key, data, 64)
	blocks := message.length() / 64
	var total = data.length()
	if not key.is_empty() { total += 64 }

	for block in 0..blocks {
		last := block == blocks - 1
		var counted = (block + 1) * 64
		if last { counted = total }

		m := (0..MESSAGE_WORDS).map(index => word(message, block * 64 + index * 4, 4))
		compress32(h, iv, m, counted, last)
	}

	return digest(h, length, 4)
}

// Message word schedule shared by BLAKE2b (12 rounds, rows 0-9 then 0-1 again) and
// BLAKE2s (10 rounds).
fn sigma() List[List[UInt]] {
	return [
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
}

// Reads a little-endian word of `width` bytes at `at`, zero padding past the end of
// `data`.
fn word(data &Bytes, at, width UInt) Int {
	var value = 0

	for offset in 0..width {
		index := at + offset
		if index < data.length() {
			value = value | (data.get(index).to_int() << ((8 * offset).to_int() or 0))
		}
	}

	return value
}

// The padded input: the key block (if any) followed by the data, zero filled to a whole
// number of blocks (at least one).
fn padded(key, data &Bytes, block UInt) Bytes {
	var out = BytesBuilder()

	if not key.is_empty() {
		out.append_bytes(key)
		for fill in key.length()..block {
			out.append(0)
		}
	}

	out.append_bytes(data)

	var written = data.length()
	if not key.is_empty() { written = block + data.length() }

	var fill_to = ((written + block - 1) / block) * block
	if fill_to == 0 {
		fill_to = block
	}
	for fill in written..fill_to {
		out.append(0)
	}
	return out.build()
}

fn check(length UInt, key &Bytes, max UInt) Void {
	if length < 1 or length > max {
		panic(f"blake2: digest length must be 1 through {max}")
	}
	if key.length() > max {
		panic(f"blake2: key must be at most {max} bytes")
	}
}
