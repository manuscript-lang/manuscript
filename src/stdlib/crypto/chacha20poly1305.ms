import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	constant_time_equal from "@std/crypto/crypto.ms",

	signed from "@std/internal/runtime/count.ms",
)

/*
Encrypts or decrypts `data` with the ChaCha20 stream cipher (RFC 8439); the same call does both.
`key` is 32 bytes, `nonce` 12 bytes and `counter` the initial 32-bit block counter (normally 1 after the Poly1305 key block).
Returns EINVAL for a wrong key or nonce length, a `counter` outside 0 through 2^32 - 1, or data that needs more blocks than the 32-bit counter has left.
Never reuse a key and nonce pair.
*/
export fn chacha20(key, nonce &Bytes, counter UInt, data &Bytes) Bytes! {
	if not check_key_nonce(key, nonce) or counter > 4294967295 {
		return error(Error("crypto: invalid input", kind: "EINVAL"))
	}
	if not fits_counter(counter, data.length()) {
		return error(Error("crypto: invalid input", kind: "EINVAL"))
	}

	return ok(xor_stream(key, counter, nonce, data))
}

MAC_BLOCK UInt := 16
KEY_WORDS UInt := 8
NONCE_WORDS UInt := 3
STATE_WORDS UInt := 16
BLOCKS UInt := 4
WORD_SIZE UInt := 4

// The little-endian 32-bit word at `at`, shifted right by `shift`; callers pass
// offsets inside the key or block.
fn limbs_load(data &Bytes, at UInt, shift Int) Int {
	return data.uint32_le(at).get_or(0).to_int() >>> shift
}

// Computes the Poly1305 one-time authenticator (RFC 8439) of `data` with a 32-byte
// one-time key and returns 16 bytes; a key of any other length returns EINVAL. Use each
// key for one message only. Prefer `chacha20poly1305_seal` unless you are implementing
// a protocol that needs the bare authenticator.
export fn poly1305(key, data &Bytes) Bytes! {
	if key.length() != 32 {
		return error(Error("crypto: invalid input", kind: "EINVAL"))
	}

	var state = Poly(
		r0: limbs_load(key, 0, 0) & 67108863, r1: limbs_load(key, 3, 2) & 67108611,
		r2: limbs_load(key, 6, 4) & 67092735, r3: limbs_load(key, 9, 6) & 66076671,
		r4: limbs_load(key, 12, 8) & 1048575, h0: 0, h1: 0, h2: 0, h3: 0, h4: 0
	)
	var position UInt = 0

	while position < data.length() {
		if data.length() - position >= MAC_BLOCK {
			state.absorb(data.view(position, position + MAC_BLOCK), 16777216)
		} else {
			state.absorb(message_block(data, position), 0)
		}

		position += 16
	}

	return ok(state.tag(key))
}

// The 16-byte block of `data` at `position`; a short final block gets a 1 byte, then
// zeros.
fn message_block(data &Bytes, position UInt) Bytes {
	var chunk = BytesBuilder()
	remaining := data.length() - position

	if remaining >= MAC_BLOCK {
		for offset in 0..MAC_BLOCK {
			chunk.append(data.get(position + offset))
		}
		return chunk.build()
	}

	for offset in 0..remaining {
		chunk.append(data.get(position + offset))
	}
	chunk.append(1)
	for offset in remaining + 1..MAC_BLOCK {
		chunk.append(0)
	}
	return chunk.build()
}

// The Poly1305 accumulator `h` and clamped key `r`, each in five 26-bit limbs.
type Poly {
	r0, r1, r2, r3, r4, h0, h1, h2, h3, h4 Int
}

// Adds block `m` (with the high bit `hibit`) to the accumulator and multiplies by `r`
// modulo 2^130 - 5.
fn var Poly.absorb(m &Bytes, hibit Int) Void {
	mask := 67108863
	s1 := self.r1 * 5
	s2 := self.r2 * 5
	s3 := self.r3 * 5
	s4 := self.r4 * 5
	self.h0 += limbs_load(m, 0, 0) & mask
	self.h1 += limbs_load(m, 3, 2) & mask
	self.h2 += limbs_load(m, 6, 4) & mask
	self.h3 += limbs_load(m, 9, 6) & mask
	self.h4 += limbs_load(m, 12, 8) | hibit

	h0 := self.h0
	h1 := self.h1
	h2 := self.h2
	h3 := self.h3
	h4 := self.h4
	var d0 = h0 * self.r0 + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1
	var d1 = h0 * self.r1 + h1 * self.r0 + h2 * s4 + h3 * s3 + h4 * s2
	var d2 = h0 * self.r2 + h1 * self.r1 + h2 * self.r0 + h3 * s4 + h4 * s3
	var d3 = h0 * self.r3 + h1 * self.r2 + h2 * self.r1 + h3 * self.r0 + h4 * s4
	var d4 = h0 * self.r4 + h1 * self.r3 + h2 * self.r2 + h3 * self.r1 + h4 * self.r0
	var carry = d0 >>> 26
	self.h0 = d0 & mask
	d1 += carry
	carry = d1 >>> 26
	self.h1 = d1 & mask
	d2 += carry
	carry = d2 >>> 26
	self.h2 = d2 & mask
	d3 += carry
	carry = d3 >>> 26
	self.h3 = d3 & mask
	d4 += carry
	carry = d4 >>> 26
	self.h4 = d4 & mask
	self.h0 += carry * 5
	carry = self.h0 >>> 26
	self.h0 = self.h0 & mask
	self.h1 += carry
}

// Fully carries the accumulator, then reduces it below 2^130 - 5 without branching on
// its value (the choice is a mask, so the time taken does not depend on the secret).
fn var Poly.reduce() Void {
	mask := 67108863
	var carry = self.h1 >>> 26
	self.h1 = self.h1 & mask
	self.h2 += carry
	carry = self.h2 >>> 26
	self.h2 = self.h2 & mask
	self.h3 += carry
	carry = self.h3 >>> 26
	self.h3 = self.h3 & mask
	self.h4 += carry
	carry = self.h4 >>> 26
	self.h4 = self.h4 & mask
	self.h0 += carry * 5
	carry = self.h0 >>> 26
	self.h0 = self.h0 & mask
	self.h1 += carry

	var g0 = self.h0 + 5
	carry = g0 >>> 26
	g0 = g0 & mask

	var g1 = self.h1 + carry
	carry = g1 >>> 26
	g1 = g1 & mask

	var g2 = self.h2 + carry
	carry = g2 >>> 26
	g2 = g2 & mask

	var g3 = self.h3 + carry
	carry = g3 >>> 26
	g3 = g3 & mask

	g4 := self.h4 + carry - 67108864

	// g4 is negative exactly when h < 2^130 - 5, so keep h in that case.
	keep := g4 >> 63
	take := ~keep
	self.h0 = (self.h0 & keep) | (g0 & take)
	self.h1 = (self.h1 & keep) | (g1 & take)
	self.h2 = (self.h2 & keep) | (g2 & take)
	self.h3 = (self.h3 & keep) | (g3 & take)
	self.h4 = (self.h4 & keep) | (g4 & mask & take)
}

// The 16-byte tag: the reduced accumulator plus the key's last 16 bytes, modulo 2^128.
fn var Poly.tag(key &Bytes) Bytes {
	self.reduce()

	word_mask := 4294967295
	var f0 = ((self.h0 | (self.h1 << 26)) & word_mask) + limbs_load(key, 16, 0)
	var f1 = (
		(((self.h1 >>> 6) | (self.h2 << 20)) & word_mask) + limbs_load(key, 20, 0)
	)
	var f2 = (
		(((self.h2 >>> 12) | (self.h3 << 14)) & word_mask) + limbs_load(key, 24, 0)
	)
	var f3 = (
		(((self.h3 >>> 18) | (self.h4 << 8)) & word_mask) + limbs_load(key, 28, 0)
	)
	f1 += f0 >>> 32
	f2 += f1 >>> 32
	f3 += f2 >>> 32

	var out = BytesBuilder()
	for word in [f0, f1, f2, f3] {
		out.append_uint32_le(word.to_uint32_wrapping())
	}
	return out.build()
}

fn pad16(var out &BytesBuilder, length UInt) Void {
	for index in length % 16..MAC_BLOCK {
		if length % 16 != 0 {
			out.append(0)
		}
	}
}

fn tag_for(key, nonce, associated_data, ciphertext &Bytes) Bytes! {
	one_time := block(key, 0, nonce)
	var mac = BytesBuilder()
	mac.append_bytes(associated_data)
	pad16(mac, associated_data.length())
	mac.append_bytes(ciphertext)
	pad16(mac, ciphertext.length())
	mac.append_uint64_le(associated_data.length())
	mac.append_uint64_le(ciphertext.length())
	return poly1305(one_time.view(0, 32), mac.build())
}

// Encrypts and authenticates `plaintext` with ChaCha20-Poly1305 (RFC 8439), returning
// the ciphertext followed by a 16-byte tag.
// `key` is 32 bytes and `nonce` 12 bytes; a wrong length returns EINVAL. The caller
// supplies a nonce that is never reused with the key.
export fn chacha20poly1305_seal(key, nonce, plaintext, associated_data &Bytes) Bytes! {
	if not check_key_nonce(key, nonce) or not fits_counter(1, plaintext.length()) {
		return error(Error("crypto: invalid input", kind: "EINVAL"))
	}

	ciphertext := xor_stream(key, 1, nonce, plaintext)
	tag := tag_for(key, nonce, associated_data, ciphertext)?
	var out = BytesBuilder()
	out.append_bytes(ciphertext)
	out.append_bytes(tag)
	return ok(out.build())
}

// Authenticates and decrypts a value produced by `chacha20poly1305_seal`. A wrong key,
// nonce or associated data, or an altered ciphertext, returns EAUTH. A key or nonce of
// the wrong length, or `sealed` input shorter than the 16-byte tag, returns EINVAL.
export fn chacha20poly1305_open(key, nonce, sealed, associated_data &Bytes) Bytes! {
	if (
		not check_key_nonce(key, nonce) or sealed.length() < 16
		or not fits_counter(1, sealed.length() - 16)
	) {
		return error(Error("crypto: invalid input", kind: "EINVAL"))
	}

	split := sealed.length() - 16
	ciphertext := sealed.view(0, split)
	tag := sealed.view(split, sealed.length())
	expected := tag_for(key, nonce, associated_data, ciphertext)?
	if not constant_time_equal(expected, tag) {
		return error(Error("crypto: authentication failed", kind: "EAUTH"))
	}

	return ok(xor_stream(key, 1, nonce, ciphertext))
}

fn rotl32(value, count Int) Int {
	return ((value << count) | (value >>> (32 - count))) & 4294967295
}

fn quarter(var state &List[Int], a, b, c, d UInt) Void {
	var va = state[a]
	var vb = state[b]
	var vc = state[c]
	var vd = state[d]
	va = (va + vb) & 4294967295
	vd = rotl32(vd ^ va, 16)
	vc = (vc + vd) & 4294967295
	vb = rotl32(vb ^ vc, 12)
	va = (va + vb) & 4294967295
	vd = rotl32(vd ^ va, 8)
	vc = (vc + vd) & 4294967295
	vb = rotl32(vb ^ vc, 7)
	state.set(a, va)
	state.set(b, vb)
	state.set(c, vc)
	state.set(d, vd)
}

// The 16-word ChaCha20 input state (RFC 8439): constants, the key, the 32-bit counter
// and the 12-byte nonce.
fn initial_state(key &Bytes, counter UInt, nonce &Bytes) List[Int] {
	var initial = [1634760805, 857760878, 2036477234, 1797285236]
	for index in 0..KEY_WORDS {
		initial.append(limbs_load(key, index * 4, 0))
	}
	initial.append(counter.to_int() or 0)
	for index in 0..NONCE_WORDS {
		initial.append(limbs_load(nonce, index * 4, 0))
	}
	return initial
}

// Runs the 20 ChaCha rounds over `initial` and returns the 16 keystream words.
fn keystream(initial &List[Int]) List[Int] {
	var state = initial.clone()

	for round in 0..10 {
		quarter(state, 0, 4, 8, 12)
		quarter(state, 1, 5, 9, 13)
		quarter(state, 2, 6, 10, 14)
		quarter(state, 3, 7, 11, 15)
		quarter(state, 0, 5, 10, 15)
		quarter(state, 1, 6, 11, 12)
		quarter(state, 2, 7, 8, 13)
		quarter(state, 3, 4, 9, 14)
	}

	for index in 0..STATE_WORDS {
		state.set(index, (state[index] + initial[index]) & 4294967295)
	}
	return state
}

// One 64-byte ChaCha20 keystream block for a 32-byte key, 32-bit counter and 12-byte
// nonce.
fn block(key &Bytes, counter UInt, nonce &Bytes) Bytes {
	words := keystream(initial_state(key, counter, nonce))
	var out = BytesBuilder()
	for word in words {
		out.append_uint32_le(word.to_uint32_wrapping())
	}
	return out.build()
}

fn check_key_nonce(key, nonce &Bytes) Bool {
	return key.length() == 32 and nonce.length() == 12
}

// Whether `length` bytes fit in the block counter space left from `counter` (RFC 8439
// counters are 32 bits).
fn fits_counter(counter, length UInt) Bool {
	return (length + 63) / 64 <= 4294967296 - counter
}

// XORs the keystream block `words` into `data` from `position` on, into `out`; returns
// the position after the last byte used.
fn xor_words(var out &BytesBuilder, data &Bytes, words &List[Int], position UInt) UInt {
	var at = position

	for word in words {
		room := data.length() - at

		for offset in 0..(if room < 4 { room } else { 4 }) {
			pad := (word >>> (8 * signed(offset))) & 255
			out.append((data.get(at).to_int() ^ pad).to_uint8_wrapping())
			at += 1
		}
	}

	return at
}

// Four blocks at once: lane `k` of every vector is the state word of block
// `counter + k`, so the rounds are plain lane-wise adds, xors and rotates with no
// shuffles.
fn rotl_lanes(value Simd[UInt32, 4], count Int) Simd[UInt32, 4] {
	return value.shift_left(count) | value.shift_right(32 - count)
}

fn quarter_lanes(var state &List[Simd[UInt32, 4]], a, b, c, d UInt) Void {
	var va = state[a]
	var vb = state[b]
	var vc = state[c]
	var vd = state[d]
	va += vb
	vd = rotl_lanes(vd ^ va, 16)
	vc += vd
	vb = rotl_lanes(vb ^ vc, 12)
	va += vb
	vd = rotl_lanes(vd ^ va, 8)
	vc += vd
	vb = rotl_lanes(vb ^ vc, 7)
	state.set(a, va)
	state.set(b, vb)
	state.set(c, vc)
	state.set(d, vd)
}

// The 64 keystream words of four consecutive blocks starting at `counter`: word `j` of
// block `k` is at index `j * 4 + k`.
fn keystream_lanes(initial &List[Int], counter Int) List[Int] {
	var state = initial.map(word => Simd[UInt32, 4](fill: word.to_uint32_wrapping()))
	var counters List[UInt32] = [0, 1, 2, 3]
	lanes Simd[UInt32, 4] := counters.load(0)
	state.set(12, Simd[UInt32, 4](fill: counter.to_uint32_wrapping()) + lanes)

	start := state.clone()

	for round in 0..10 {
		quarter_lanes(state, 0, 4, 8, 12)
		quarter_lanes(state, 1, 5, 9, 13)
		quarter_lanes(state, 2, 6, 10, 14)
		quarter_lanes(state, 3, 7, 11, 15)
		quarter_lanes(state, 0, 5, 10, 15)
		quarter_lanes(state, 1, 6, 11, 12)
		quarter_lanes(state, 2, 7, 8, 13)
		quarter_lanes(state, 3, 4, 9, 14)
	}

	var words = [0].repeated(STATE_WORDS * BLOCKS)

	for index in 0..STATE_WORDS {
		sum := state[index] + start[index]
		for lane in 0..BLOCKS {
			words.set(index * BLOCKS + lane, sum.lane(signed(lane)).to_int())
		}
	}

	return words
}

// XORs the bytes of one word at `at`, least significant byte first.
fn xor_word(data &Bytes, var out &List[UInt8], at UInt, word Int) Void {
	for byte in 0..WORD_SIZE {
		pad := ((word >>> (8 * signed(byte))) & 255).to_uint8_wrapping()
		out.set(at + byte, data.get(at + byte) ^ pad)
	}
}

// XORs 256 bytes at `position` with the four blocks of `words`.
fn xor_lanes(data &Bytes, var out &List[UInt8], position UInt, words &List[Int]) Void {
	for lane in 0..BLOCKS {
		for word in 0..STATE_WORDS {
			at := position + lane * 64 + word * WORD_SIZE
			xor_word(data, out, at, words[word * BLOCKS + lane])
		}
	}
}

// XORs the bytes of one block at `position` with its keystream `words`; the last block
// may be partial.
fn xor_block(data &Bytes, var out &List[UInt8], position UInt, words &List[Int]) Void {
	var count UInt = data.length() - position
	if count > 64 { count = 64 }

	for offset in 0..count {
		word := words[(offset / WORD_SIZE).to_int() or 0]
		shift := 8 * ((offset % WORD_SIZE).to_int() or 0)
		pad := ((word >>> shift) & 255).to_uint8_wrapping()
		out.set(position + offset, data.get(position + offset) ^ pad)
	}
}

fn xor_stream(key &Bytes, counter UInt, nonce, data &Bytes) Bytes {
	n := data.length()
	var out List[UInt8] = [0].repeated(n)
	var state = initial_state(key, counter, nonce)
	var position UInt = 0
	var index = counter

	while position + 256 <= n {
		xor_lanes(data, out, position, keystream_lanes(state, signed(index)))
		position += 256
		index += 4
	}

	while position < n {
		state.set(12, signed(index))
		xor_block(data, out, position, keystream(state))
		position += 64
		index += 1
	}

	return Bytes(out)
}
