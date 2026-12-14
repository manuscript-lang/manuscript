import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	constant_time_equal from "@std/crypto/crypto.ms",

	signed from "@std/internal/runtime/errors.ms",
)

fn crypto_invalid() Error {
	return Error("crypto: invalid input", kind: "EINVAL")
}

/*
Encrypts or decrypts `data` with the ChaCha20 stream cipher (RFC 8439); the same call does both.
`key` is 32 bytes, `nonce` 12 bytes and `counter` the initial 32-bit block counter (normally 1 after the Poly1305 key block).
Returns EINVAL for a wrong key or nonce length, a `counter` outside 0 through 2^32 - 1, or data that needs more blocks than the 32-bit counter has left.
Never reuse a key and nonce pair.
*/
export fn chacha20(key, nonce &Bytes, counter UInt, data &Bytes) Bytes! {
	if not check_key_nonce(key, nonce) or counter > U32_MASK_U {
		return error(crypto_invalid())
	}
	if not fits_counter(counter, data.length()) { return error(crypto_invalid()) }

	return ok(xor_stream(key, counter, nonce, data))
}

MAC_BLOCK UInt := 16
KEY_WORDS UInt := 8
NONCE_WORDS UInt := 3
STATE_WORDS UInt := 16
U32_MASK Int := 0xFFFFFFFF
U32_MASK_U UInt := 0xFFFFFFFF
LIMB_MASK Int := 0x3FFFFFF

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
	if key.length() != 32 { return error(crypto_invalid()) }

	var state = Poly(
		r0: limbs_load(key, 0, 0) & LIMB_MASK, r1: limbs_load(key, 3, 2) & 0x3FFFF03,
		r2: limbs_load(key, 6, 4) & 0x3FFC0FF, r3: limbs_load(key, 9, 6) & 0x3F03FFF,
		r4: limbs_load(key, 12, 8) & 0x00FFFFF
	)
	var position UInt = 0

	while position < data.length() {
		if data.length() - position >= MAC_BLOCK {
			state.absorb(data.view(position, position + MAC_BLOCK), 0x1000000)
		} else {
			state.absorb(final_block(data, position), 0)
		}

		position += MAC_BLOCK
	}

	return ok(state.tag(key))
}

// Pads the short final block of `data` at `position` with a 1 byte and trailing zeros.
fn final_block(data &Bytes, position UInt) Bytes {
	remaining := data.length() - position
	var chunk = BytesBuilder()
	chunk.append_bytes(data.view(position, data.length()))
	chunk.append(1)
	for offset in remaining + 1..MAC_BLOCK {
		chunk.append(0)
	}
	return chunk.build()
}

// The Poly1305 accumulator `h` and clamped key `r`, each in five 26-bit limbs.
type Poly {
	r0, r1, r2, r3, r4 Int
	h0, h1, h2, h3, h4 Int = 0
}

// Adds block `m` (with the high bit `hibit`) to the accumulator and multiplies by `r`
// modulo 2^130 - 5.
fn var Poly.absorb(m &Bytes, hibit Int) Void {
	s1 := self.r1 * 5
	s2 := self.r2 * 5
	s3 := self.r3 * 5
	s4 := self.r4 * 5
	self.h0 += limbs_load(m, 0, 0) & LIMB_MASK
	self.h1 += limbs_load(m, 3, 2) & LIMB_MASK
	self.h2 += limbs_load(m, 6, 4) & LIMB_MASK
	self.h3 += limbs_load(m, 9, 6) & LIMB_MASK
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
	self.h0 = d0 & LIMB_MASK
	d1 += carry
	carry = d1 >>> 26
	self.h1 = d1 & LIMB_MASK
	d2 += carry
	carry = d2 >>> 26
	self.h2 = d2 & LIMB_MASK
	d3 += carry
	carry = d3 >>> 26
	self.h3 = d3 & LIMB_MASK
	d4 += carry
	carry = d4 >>> 26
	self.h4 = d4 & LIMB_MASK
	self.h0 += carry * 5
	carry = self.h0 >>> 26
	self.h0 = self.h0 & LIMB_MASK
	self.h1 += carry
}

// Fully carries the accumulator, then reduces it below 2^130 - 5 without branching on
// its value (the choice is a mask, so the time taken does not depend on the secret).
fn var Poly.reduce() Void {
	var carry = self.h1 >>> 26
	self.h1 = self.h1 & LIMB_MASK
	self.h2 += carry
	carry = self.h2 >>> 26
	self.h2 = self.h2 & LIMB_MASK
	self.h3 += carry
	carry = self.h3 >>> 26
	self.h3 = self.h3 & LIMB_MASK
	self.h4 += carry
	carry = self.h4 >>> 26
	self.h4 = self.h4 & LIMB_MASK
	self.h0 += carry * 5
	carry = self.h0 >>> 26
	self.h0 = self.h0 & LIMB_MASK
	self.h1 += carry

	var g0 = self.h0 + 5
	carry = g0 >>> 26
	g0 = g0 & LIMB_MASK

	var g1 = self.h1 + carry
	carry = g1 >>> 26
	g1 = g1 & LIMB_MASK

	var g2 = self.h2 + carry
	carry = g2 >>> 26
	g2 = g2 & LIMB_MASK

	var g3 = self.h3 + carry
	carry = g3 >>> 26
	g3 = g3 & LIMB_MASK

	g4 := self.h4 + carry - 0x4000000

	// g4 is negative exactly when h < 2^130 - 5, so keep h in that case.
	keep := g4 >> 63
	take := ~keep
	self.h0 = (self.h0 & keep) | (g0 & take)
	self.h1 = (self.h1 & keep) | (g1 & take)
	self.h2 = (self.h2 & keep) | (g2 & take)
	self.h3 = (self.h3 & keep) | (g3 & take)
	self.h4 = (self.h4 & keep) | (g4 & LIMB_MASK & take)
}

// The 16-byte tag: the reduced accumulator plus the key's last 16 bytes, modulo 2^128.
fn var Poly.tag(key &Bytes) Bytes {
	self.reduce()

	var f0 = ((self.h0 | (self.h1 << 26)) & U32_MASK) + limbs_load(key, 16, 0)
	var f1 = ((((self.h1 >>> 6) | (self.h2 << 20)) & U32_MASK) + limbs_load(key, 20, 0))
	var f2 = (
		(((self.h2 >>> 12) | (self.h3 << 14)) & U32_MASK) + limbs_load(key, 24, 0)
	)
	var f3 = ((((self.h3 >>> 18) | (self.h4 << 8)) & U32_MASK) + limbs_load(key, 28, 0))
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
	rem := length % MAC_BLOCK
	if rem == 0 { return }

	for index in rem..MAC_BLOCK {
		out.append(0)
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
		return error(crypto_invalid())
	}

	ciphertext := xor_stream(key, 1, nonce, plaintext)
	tag := tag_for(key, nonce, associated_data, ciphertext)?
	return ok(ciphertext.concat(tag))
}

// Authenticates and decrypts a value produced by `chacha20poly1305_seal`. A wrong key,
// nonce or associated data, or an altered ciphertext, returns EAUTH. A key or nonce of
// the wrong length, or `sealed` input shorter than the 16-byte tag, returns EINVAL.
export fn chacha20poly1305_open(key, nonce, sealed, associated_data &Bytes) Bytes! {
	if (
		not check_key_nonce(key, nonce) or sealed.length() < MAC_BLOCK
		or not fits_counter(1, sealed.length() - MAC_BLOCK)
	) {
		return error(crypto_invalid())
	}

	split := sealed.length() - MAC_BLOCK
	ciphertext := sealed.view(0, split)
	tag := sealed.view(split, sealed.length())
	expected := tag_for(key, nonce, associated_data, ciphertext)?
	if not constant_time_equal(expected, tag) {
		return error(Error("crypto: authentication failed", kind: "EAUTH"))
	}

	return ok(xor_stream(key, 1, nonce, ciphertext))
}

fn rotl32(value, count Int) Int {
	return ((value << count) | (value >>> (32 - count))) & U32_MASK
}

fn quarter(var state &List[Int], a, b, c, d UInt) Void {
	var va = state[a]
	var vb = state[b]
	var vc = state[c]
	var vd = state[d]
	va = (va + vb) & U32_MASK
	vd = rotl32(vd ^ va, 16)
	vc = (vc + vd) & U32_MASK
	vb = rotl32(vb ^ vc, 12)
	va = (va + vb) & U32_MASK
	vd = rotl32(vd ^ va, 8)
	vc = (vc + vd) & U32_MASK
	vb = rotl32(vb ^ vc, 7)
	state.set(a, va)
	state.set(b, vb)
	state.set(c, vc)
	state.set(d, vd)
}

// The 16-word ChaCha20 input state (RFC 8439): constants, the key, the 32-bit counter
// and the 12-byte nonce.
fn initial_state(key &Bytes, counter UInt, nonce &Bytes) List[Int] {
	var initial = [0x61707865, 0x3320646e, 0x79622d32, 0x6b206574]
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
		state.set(index, (state[index] + initial[index]) & U32_MASK)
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
	return (length + 63) / 64 <= 0x100000000 - counter
}

// XORs the keystream block `words` into `data` from `position` on, into `out`; returns
// the position after the last byte used.
fn xor_words(var out &BytesBuilder, data &Bytes, words &List[Int], position UInt) UInt {
	var at = position

	for word in words {
		room := data.length() - at

		for offset in 0..room.min(4) {
			pad := (word >>> (8 * signed(offset))) & 255
			out.append((data.get(at).to_int() ^ pad).to_uint8_wrapping())
			at += 1
		}
	}

	return at
}

fn xor_stream(key &Bytes, counter UInt, nonce, data &Bytes) Bytes {
	var out = BytesBuilder()
	var state = initial_state(key, counter, nonce)
	var position UInt = 0
	var index = counter

	while position < data.length() {
		state.set(12, signed(index))
		position = xor_words(out, data, keystream(state), position)
		index += 1
	}

	return out.build()
}
