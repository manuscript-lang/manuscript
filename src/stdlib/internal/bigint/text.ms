// ms: allow_effect ffi

// Parsing and formatting of `BigInt` text in radixes 2 to 36.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	BigInt from "@std/math/math.ms",

	DIGITS,
	ebadmsg,
	einval,
	eoverflow,
	msstd_big_abs,
	msstd_big_bits,
	msstd_big_from_le,
	msstd_big_sign,
	msstd_big_to_le,
	msstd_bigint_from_int,
	msstd_bigint_to_int from "@std/internal/bigint/bigint.ms",
	msrt_bigint_to_string from "@std/internal/runtime/math.ms",
)

// The digit value of an ASCII byte, or 255 when it is not a digit.
fn digit_of(byte Int) Int {
	if byte >= 48 and byte <= 57 { return byte - 48 }
	if byte >= 97 and byte <= 122 { return byte - 87 }
	if byte >= 65 and byte <= 90 { return byte - 55 }

	return 255
}

// Whether `radix` is a power of two, so each digit is a fixed run of bits.
fn is_pow2_radix(radix Int) Bool {
	return (radix & (radix - 1)) == 0
}

// The bits one digit of a power-of-two `radix` holds.
fn bits_per_digit(radix Int) Int {
	var bpd = 1
	while (1 << bpd) < radix { bpd += 1 }
	return bpd
}

// How a radix is split into chunks that fit a machine word: `chunk` digits make
// `chunk_pow` (radix to the power `chunk`).
type Chunks {
	radix, chunk_pow Int
	chunk UInt
}

fn chunks_of(radix Int) Chunks {
	var k UInt = 0
	var p = 1
	limit := 1152921504606846976 / radix

	while p <= limit {
		p *= radix
		k += 1
	}

	return Chunks(radix: radix, chunk: k, chunk_pow: p)
}

// Digit text being parsed: the bytes, how they split into chunks, and the powers that
// join the halves of a long run.
type Parser {
	raw Bytes
	chunks Chunks
	powers List[BigInt]
}

// Reads `raw[start..end]` chunk by chunk, most significant first.
fn Parser.linear(start, end UInt) BigInt {
	var acc = msstd_bigint_from_int(0)
	chunk := self.chunks.chunk
	radix := self.chunks.radix
	c_big := msstd_bigint_from_int(self.chunks.chunk_pow)
	var at = start

	while at < end {
		take := (end - at).min(chunk)
		var word = 0
		var scale = 1

		for i in 0..take {
			word = word * radix + digit_of(self.raw.get(at + i).to_int())
			scale *= radix
		}

		mul := if take == chunk { c_big.clone() } else { msstd_bigint_from_int(scale) }
		acc = acc * mul + msstd_bigint_from_int(word)
		at += take
	}

	return acc
}

// Reads `raw[start..end]` by splitting it into a high and a low half, using the first
// `max_lvl` powers.
fn Parser.divide(start, end, max_lvl UInt) BigInt {
	chunk := self.chunks.chunk
	if end - start <= chunk * 8 { return self.linear(start, end) }

	var lvl UInt = 0
	while lvl + 1 < max_lvl and (chunk << ((lvl + 1).to_int() or 0)) < end - start {
		lvl += 1
	}

	lo_len := chunk << (lvl.to_int() or 0)
	if lo_len >= end - start { return self.linear(start, end) }

	mid := end - lo_len
	hi := self.divide(start, mid, lvl)
	lo := self.divide(mid, end, lvl)
	return hi * self.powers[lvl] + lo
}

// Parses digits of a power-of-two radix by placing each digit's bits directly.
fn parse_pow2(raw &Bytes, start UInt, radix Int, neg Bool) BigInt {
	total := raw.length()
	len := total - start
	bpd := bits_per_digit(radix).to_uint64() or 0
	nbytes := (len * bpd + 7) / 8 + 1
	zero UInt8 := 0
	var mag = [zero].repeated(nbytes)

	for i in 0..len {
		v := digit_of(raw.get(total - 1 - i).to_int())

		for k in 0..bpd {
			if ((v >>> (k.to_int() or 0)) & 1) == 0 { continue }

			bit := i * bpd + k
			byte_idx := bit / 8
			bit_idx := (bit % 8).to_int() or 0
			mag[byte_idx] = (mag[byte_idx].to_int() | (1 << bit_idx)).to_uint8() or zero
		}
	}

	return msstd_big_from_le(if neg { 1 } else { 0 }, Bytes(mag), nbytes)
}

// Parses digits of any other radix by chunks, halving long runs.
fn parse_chunked(raw &Bytes, start UInt, radix Int) BigInt {
	total := raw.length()
	chunks := chunks_of(radix)
	var powers = [msstd_bigint_from_int(chunks.chunk_pow)]
	var step = chunks.chunk

	while step * 2 < total - start {
		last := powers[powers.length() - 1].clone()
		powers.append(last * last)
		step *= 2
	}

	levels := powers.length()
	parser := Parser(raw: raw.clone(), chunks: chunks, powers: powers)
	return parser.divide(start, total, levels)
}

// The most digits to read, from the radix and the optional bound; EINVAL when either is
// out of range.
fn digit_limit(radix Int, max_digits UInt?) UInt! {
	lim := max_digits or 9223372036854775807
	if radix < 2 or radix > 36 { return einval() }

	return ok(lim)
}

// Whether every byte of `raw[start..]` is a digit of `radix`.
fn all_digits(raw &Bytes, start UInt, radix Int) Bool {
	for i in start..raw.length() {
		if digit_of(raw.get(i).to_int()) >= radix { return false }
	}
	return true
}

export fn msstd_bigint_parse(text &String, radix Int, max_digits UInt?) BigInt! {
	lim := digit_limit(radix, max_digits)?
	raw := text.view_bytes()
	total := raw.length()
	first := if total > 0 { raw.get(0).to_int() } else { 0 }
	var start UInt = 0
	if first == 45 or first == 43 { start = 1 }

	neg := first == 45
	if total - start > lim { return eoverflow() }
	if total == start { return ebadmsg() }
	if not all_digits(raw, start, radix) { return ebadmsg() }
	if is_pow2_radix(radix) { return ok(parse_pow2(raw, start, radix, neg)) }

	val := parse_chunked(raw, start, radix)
	return ok(if neg { -val } else { val })
}

// The digit `i` of the little-endian magnitude `mag`, `bpd` bits wide.
fn pow2_digit(mag &List[UInt8], i, bpd UInt) UInt {
	var dig = 0

	for k in 0..bpd {
		bit := i * bpd + k
		bit_idx := (bit % 8).to_int() or 0
		dig = dig | (((mag[bit / 8].to_int() >>> bit_idx) & 1) << (k.to_int() or 0))
	}

	return dig.to_uint64() or 0
}

// Formats the magnitude of `a` in a power-of-two radix by reading digit bits directly.
fn format_pow2(hold a &BigInt, radix Int, neg Bool) String {
	bpd := bits_per_digit(radix).to_uint64() or 0
	bits := msstd_big_bits(a).to_uint64() or 0
	var count UInt = 1
	if bits != 0 { count = (bits + bpd - 1) / bpd }

	nbytes := (count * bpd) / 8 + 1
	zero UInt8 := 0
	var mag = [zero].repeated(nbytes)
	void msstd_big_to_le(a, mag, nbytes)

	dbytes := DIGITS.view_bytes()
	var out = BytesBuilder()
	if neg { out.append(45) }

	var i = count

	while i > 0 {
		i -= 1
		out.append(dbytes.get(pow2_digit(mag, i, bpd)))
	}

	return out.drain_string() or ""
}

// Appends `val` in `radix`, left-padded with zeros to `pad` digits.
fn format_leaf(val, radix Int, pad UInt, var out &BytesBuilder) Void {
	dbytes := DIGITS.view_bytes()
	var tmp List[UInt8] = []
	var v = val

	while v > 0 {
		tmp.append(dbytes.get((v % radix).to_uint64() or 0))
		v /= radix
	}

	while tmp.length() < pad { tmp.append(48) }

	if tmp.is_empty() and pad == 0 {
		out.append(48)
		return
	}

	var i = tmp.length()

	while i > 0 {
		i -= 1
		out.append(tmp[i])
	}
}

// A number being written: its radix, how it splits into chunks, and the powers that
// divide it into halves.
type Writer {
	chunks Chunks
	powers List[BigInt]
}

// Writes `a` in `pad` digits or more, splitting at the power for level `lvl`.
fn Writer.emit(hold a &BigInt, lvl, pad UInt, var out &BytesBuilder) Void {
	if lvl == 0 {
		v := msstd_bigint_to_int(a) or 0
		format_leaf(v, self.chunks.radix, pad, out)
		return
	}

	lo_digits := self.chunks.chunk << ((lvl - 1).to_int() or 0)
	split := self.powers[lvl - 1].clone()

	if a.compare(split) < 0 {
		if pad > lo_digits { self.zeros(pad - lo_digits, out) }
		self.emit(a, lvl - 1, if pad > lo_digits { lo_digits } else { pad }, out)
		return
	}

	hi_pad := if pad > lo_digits { pad - lo_digits } else { 0 }
	self.emit(a / split, lvl - 1, hi_pad, out)
	self.emit(a % split, lvl - 1, lo_digits, out)
}

// Appends `count` zero digits.
fn Writer.zeros(count UInt, var out &BytesBuilder) Void {
	for _z in 0..count { out.append(48) }
}

export fn msstd_bigint_to_string_radix(hold a &BigInt, radix Int) String {
	if radix < 2 or radix > 36 {
		panic(f"BigInt.to_string_radix: radix must be between 2 and 36, found {radix}")
	}

	s := msstd_big_sign(a)
	if s == 0 { return "0" }
	if radix == 10 { return msrt_bigint_to_string(a) }
	if is_pow2_radix(radix) { return format_pow2(a, radix, s < 0) }

	abs_a := msstd_big_abs(a)
	chunks := chunks_of(radix)
	var powers = [msstd_bigint_from_int(chunks.chunk_pow)]

	while powers[powers.length() - 1].compare(abs_a) <= 0 {
		last := powers[powers.length() - 1].clone()
		powers.append(last * last)
	}

	var out = BytesBuilder()
	if s < 0 { out.append(45) }

	levels := powers.length()
	writer := Writer(chunks: chunks, powers: powers)
	writer.emit(abs_a, levels, 0, out)
	return out.drain_string() or ""
}
