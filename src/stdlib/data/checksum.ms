// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.random.read

// Non-cryptographic checksums and hashes: CRC-32, Adler-32, CRC-64, FNV and a seeded
// hash for hash tables. They detect accidental damage and spread keys over buckets;
// they authenticate nothing. For SHA-2, HMAC and other secure digests, see
// `@std/crypto/crypto.ms`.
import (
	Bytes from "@std/bytes.ms",
	Writable from "@std/core.ms",
	wrapping_multiply from "@std/math/bits.ms",
	secure_int from "@std/random.ms",

	ms_zlib_adler32 as zlib_adler32,
	ms_zlib_crc32 as zlib_crc32 from "@std/internal/abi/crypto.ms",
	signed from "@std/internal/runtime/count.ms",
)

/*
Computes CRC-32/ISO-HDLC (IEEE, as used by ZIP and gzip) as an unsigned 32-bit value.
Uses polynomial 0x04C11DB7 (reflected 0xEDB88320), reflected input/output,
initial register 0xFFFFFFFF and final XOR 0xFFFFFFFF. Empty input returns zero.
Reads the input without copying it. Detects accidental corruption only; it does not authenticate data.
`crc32("123456789".to_bytes())` returns 3421780262 (0xCBF43926).

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import crc32 from "@std/data/checksum.ms"

print(crc32("hello".to_bytes()))
```
*/
export fn crc32(data &Bytes) UInt32 {
	if data.is_empty() { return 0 }
	return zlib_crc32(0, data)
}

/*
Computes the RFC 1950 Adler-32 checksum used by zlib. Empty input returns one.
Starting with a = 1 and b = 0, adds each byte to a and each a to b, modulo 65521;
the result is b * 65536 + a. Reads the input without copying it.
`adler32("Wikipedia".to_bytes())` returns 300286872 (0x11E60398).
*/
export fn adler32(data &Bytes) UInt32 {
	if data.is_empty() { return 1 }
	return zlib_adler32(1, data)
}

/*
An IEEE CRC-32 checksum built from ordered chunks, retaining no input bytes.
`var sum = Crc32()` then `sum.update("123456789".to_bytes())` gives `sum.value()` = 3421780262.
Reading the value does not reset it; create a new Crc32 to start over.
*/
export type Crc32 {
	// Accumulator state, initially the empty checksum. Use update() to append data.
	state UInt32 = 0
}

// Appends these bytes to the checksum; an empty chunk leaves it unchanged.
fn var Crc32.update(data &Bytes) Void {
	if data.is_empty() { return }

	self.state = zlib_crc32(self.state, data)
}

// Returns the current checksum without resetting or otherwise changing it.
fn Crc32.value() UInt32 {
	return self.state
}

/*
An RFC 1950 Adler-32 checksum built from ordered chunks, retaining no input bytes.
`var sum = Adler32()` then `sum.update("Wikipedia".to_bytes())` gives `sum.value()` = 300286872.
Reading the value does not reset it; create a new Adler32 to start over.
*/
export type Adler32 {
	// Accumulator state, initially the empty checksum. Use update() to append data.
	state UInt32 = 1
}

// Appends these bytes to the checksum; an empty chunk leaves it unchanged.
fn var Adler32.update(data &Bytes) Void {
	if data.is_empty() { return }

	self.state = zlib_adler32(self.state, data)
}

// Returns the current checksum without resetting or otherwise changing it.
fn Adler32.value() UInt32 {
	return self.state
}

/*
Hashes `data` with 32-bit FNV-1a (offset 2166136261, prime 16777619).
These hashes spread keys over buckets; they detect nothing adversarial and authenticate nothing.
`fnv1a32("a".to_bytes())` returns 3826002220 (0xE40C292C).
*/
export fn fnv1a32(data &Bytes) UInt32 {
	var hash = 2166136261
	for index in 0..data.length() {
		hash = (
			wrapping_multiply(hash ^ data.get(index).to_int(), 16777619) &4294967295
		)
	}
	return hash.to_uint32() or 0
}

// Hashes `data` with 32-bit FNV-1, which multiplies before it XORs in each byte.
// `fnv1_32("a".to_bytes())` returns 84696446 (0x050C5D7E).
export fn fnv1_32(data &Bytes) UInt32 {
	var hash = 2166136261
	for index in 0..data.length() {
		hash = (
			(wrapping_multiply(hash, 16777619) & 4294967295) ^ data.get(index).to_int()
		)
	}
	return hash.to_uint32() or 0
}

// Hashes `data` with 64-bit FNV-1a (offset 14695981039346656037, prime 1099511628211).
// `fnv1a64("a".to_bytes())` returns 12638187200555641996 (0xAF63DC4C8601EC8C).
export fn fnv1a64(data &Bytes) UInt64 {
	var hash = -3750763034362895579
	for index in 0..data.length() {
		hash = wrapping_multiply(hash ^ data.get(index).to_int(), 1099511628211)
	}
	return unsigned(hash)
}

// Hashes `data` with 64-bit FNV-1, which multiplies before it XORs in each byte.
// `fnv1_64("a".to_bytes())` returns 12638153115695167422 (0xAF63BD4C8601B7BE).
export fn fnv1_64(data &Bytes) UInt64 {
	var hash = -3750763034362895579
	for index in 0..data.length() {
		hash = wrapping_multiply(hash, 1099511628211) ^ data.get(index).to_int()
	}
	return unsigned(hash)
}

// Selects the polynomial of a 64-bit cyclic redundancy check.
export enum Crc64Polynomial {
	// CRC-64/XZ (ECMA-182, reflected 0xC96C5795D7870F42), as used by xz and Go's
	// `crc64.ECMA`.
	Ecma
	// CRC-64/GO-ISO (reflected 0xD800000000000000), Go's `crc64.ISO`.
	Iso
}

// The reflected polynomial as an Int bit pattern.
fn Crc64Polynomial.reflected() Int {
	match self {
		Ecma => return -3932672073523589310
		Iso => return -2882303761517117440
	}
}

// Slicing tables for a reflected CRC-64: `tables[k * 256 + b]` is the register after
// byte `b` followed by `k` zero bytes. Building one table costs about as much as
// hashing 256 bytes bit by bit, so `count` is 1 for mid-size inputs.
TABLE_SIZE UInt := 256
WORD_BYTES UInt := 8

fn crc64_tables(poly Int, count UInt) List[Int] {
	var tables = [0].repeated(count * 256)

	for b in 0..TABLE_SIZE {
		var crc = signed(b)

		for bit in 0..8 {
			low := crc & 1
			crc = crc >>> 1
			if low == 1 {
				crc = crc ^ poly
			}
		}

		tables[b] = crc
	}

	for k in 1..count {
		for b in 0..TABLE_SIZE {
			prev := tables[(k - 1) * 256 + b]
			tables[k * 256 + b] = tables[(prev & 255).to_uint64() or 0] ^ (prev >>> 8)
		}
	}

	return tables
}

// Absorbs eight bytes of `data` at `index` into the register `crc` through the slicing
// tables.
fn crc64_word(crc Int, tables &List[Int], data &Bytes, index UInt) Int {
	var word = 0
	for k in 0..WORD_BYTES {
		word = word | (data.get(index + k).to_int() << (8 * signed(k)))
	}

	absorbed := crc ^ word
	var next = 0
	for k in 0..8 {
		next = next ^ tables[(7 - k) * 256 + ((absorbed >>> (8 * k)) & 255)]
	}
	return next
}

// Runs `data` through the register `crc` with lookup tables, eight bytes per step when
// `wide` and then one at a time.
fn crc64_tabled(crc, poly Int, data &Bytes, wide Bool) Int {
	length := data.length()
	tables := crc64_tables(poly, if wide { 8 } else { 1 })
	var state = crc
	var index UInt = 0

	while wide and index + 8 <= length {
		state = crc64_word(state, tables, data, index)
		index += 8
	}

	while index < length {
		state = tables[(state ^ data.get(index).to_int()) & 255] ^ (state >>> 8)
		index += 1
	}

	return state
}

// Runs `data` through the register `crc` one bit at a time, for chunks too short to
// repay building tables.
fn crc64_bitwise(crc, poly Int, data &Bytes) Int {
	var state = crc

	for byte in data.values() {
		state = state ^ byte.to_int()

		for bit in 0..8 {
			low := state & 1
			state = state >>> 1
			if low == 1 { state = state ^ poly }
		}
	}

	return state
}

/*
A 64-bit CRC built from ordered chunks, retaining no input bytes. Initial register and final XOR are all ones.
`var sum = Crc64(Crc64Polynomial.Ecma)` then `sum.update("123456789".to_bytes())` gives `sum.value()` = 11051210869376104954.
Reading the value does not reset it. It detects accidental corruption; it does not authenticate data.
*/
export type Crc64 {
	// The polynomial this checksum uses.
	polynomial Crc64Polynomial
	// Register state, stored complemented so the empty checksum is zero.
	state Int = 0
}

// Appends these bytes to the checksum; an empty chunk leaves it unchanged.
fn var Crc64.update(data &Bytes) Void {
	poly := self.polynomial.reflected()
	length := data.length()
	crc := self.state ^ (-1)
	next := if length >= 256 {
		crc64_tabled(crc, poly, data, length >= 4096)
	} else {
		crc64_bitwise(crc, poly, data)
	}
	self.state = next ^ (-1)
}

// Returns the current checksum without resetting or otherwise changing it.
fn Crc64.value() UInt64 {
	return unsigned(self.state)
}

// Computes the CRC-64 of `data` for `polynomial`.
// `crc64(Crc64Polynomial.Ecma, "123456789".to_bytes())` returns 11051210869376104954 (0x995DC9BBDF1939FA).
export fn crc64(polynomial Crc64Polynomial, data &Bytes) UInt64 {
	var sum = Crc64(polynomial: polynomial)
	sum.update(data)
	return sum.value()
}

/*
A seeded, non-cryptographic 64-bit hash for hash tables and sharding.
Equal seeds hash equal bytes to equal values on every platform; `random_seed()` draws a fresh seed per call,
so hash values are not stable across runs. Do not use it to authenticate data or defend against chosen input.
`table_hash := MapHash(seed: random_seed())` then `table_hash.hash("key")` buckets keys unpredictably.
*/
export type MapHash {
	// The seed mixed into every hash.
	seed Int
}

// Hashes text (its UTF-8 bytes) or bytes with this seed. A final 64-bit avalanche step
// makes every output bit depend on all input bits.
fn MapHash.hash[T Writable](value &T) UInt64 {
	data := value.view_bytes()
	var state = self.seed ^ (-3750763034362895579)

	for index in 0..data.length() {
		state = wrapping_multiply(
			state ^ data.get(index).to_int(), -7046029254386353131
		)
		state = state ^ (state >>> 29)
	}

	state = wrapping_multiply(state ^ (state >>> 33), -49064778989728563)
	state = wrapping_multiply(state ^ (state >>> 33), -4265267296055464877)
	return unsigned(state ^ (state >>> 33))
}

// Returns an unpredictable seed from the operating system.
export fn random_seed() Int {
	return secure_int(-9223372036854775807).get_or(0)
}

// 64-bit state is held in an Int; this reads its bit pattern as an unsigned word.
fn unsigned(raw Int) UInt64 {
	high := (raw >>> 32).to_uint64() or 0
	low := (raw & 4294967295).to_uint64() or 0
	return high * 4294967296 + low
}
