// ms: allow_effect ffi
// ms: allow_effect std.random.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	BigInt from "@std/math/math.ms",
	random_bytes from "@std/random.ms",

	msrt_bigint_to_string from "@std/internal/abi/runtime.ms",
	DIGITS, msstd_big_abs, msstd_big_bits, msstd_big_from_le, msstd_big_sign,
	msstd_big_to_le, msstd_bigint_from_int,
	msstd_bigint_to_int from "@std/internal/bigint/bigint.ms",
	invalid_data, invalid_input, limit_exceeded from "@std/internal/runtime/errors.ms",
	radix_digit from "@std/internal/text/ascii.ms",
)

// Parsing and formatting of `BigInt` text in radixes 2 to 36.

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
			word = word * radix + radix_digit(self.raw.get(at + i).to_int())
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
	while lvl + 1 < max_lvl and (chunk << ((lvl + 1).to_int_wrapping())) < end - start {
		lvl += 1
	}

	lo_len := chunk << (lvl.to_int_wrapping())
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
	bpd := bits_per_digit(radix).to_uint64_wrapping()
	nbytes := (len * bpd + 7) / 8 + 1
	var mag List[UInt8] = [0].repeated(nbytes)

	for i in 0..len {
		v := radix_digit(raw.get(total - 1 - i).to_int())

		for k in 0..bpd {
			if ((v >>> (k.to_int_wrapping())) & 1) == 0 { continue }

			bit := i * bpd + k
			byte_idx := bit / 8
			bit_idx := (bit % 8).to_int_wrapping()
			mag[byte_idx] = (mag[byte_idx].to_int() | (1 << bit_idx)).to_uint8_wrapping()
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
	if radix < 2 or radix > 36 { return error(invalid_input()) }

	return ok(lim)
}

// Whether every byte of `raw[start..]` is a digit of `radix`.
fn all_digits(raw &Bytes, start UInt, radix Int) Bool {
	for i in start..raw.length() {
		if radix_digit(raw.get(i).to_int()) >= radix { return false }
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
	if total - start > lim { return error(limit_exceeded()) }
	if total == start { return error(invalid_data()) }
	if not all_digits(raw, start, radix) { return error(invalid_data()) }
	if is_pow2_radix(radix) { return ok(parse_pow2(raw, start, radix, neg)) }

	val := parse_chunked(raw, start, radix)
	return ok(if neg { -val } else { val })
}

// The digit `i` of the little-endian magnitude `mag`, `bpd` bits wide.
fn pow2_digit(mag &List[UInt8], i, bpd UInt) UInt {
	var dig = 0

	for k in 0..bpd {
		bit := i * bpd + k
		bit_idx := (bit % 8).to_int_wrapping()
		dig = dig | (((mag[bit / 8].to_int() >>> bit_idx) & 1) << (k.to_int_wrapping()))
	}

	return dig.to_uint64_wrapping()
}

// Formats the magnitude of `a` in a power-of-two radix by reading digit bits directly.
fn format_pow2(hold a &BigInt, radix Int, neg Bool) String {
	bpd := bits_per_digit(radix).to_uint64_wrapping()
	bits := msstd_big_bits(a).to_uint64_wrapping()
	var count UInt = 1
	if bits != 0 { count = (bits + bpd - 1) / bpd }

	nbytes := (count * bpd) / 8 + 1
	var mag List[UInt8] = [0].repeated(nbytes)
	void msstd_big_to_le(a, mag, nbytes)

	dbytes := DIGITS.view_bytes()
	var out = BytesBuilder()
	if neg { out.append(b'-') }

	var i = count

	while i > 0 {
		i -= 1
		out.append(dbytes.get(pow2_digit(mag, i, bpd)))
	}

	return out.drain().decode_utf8() or ""
}

// Appends `val` in `radix`, left-padded with zeros to `pad` digits.
fn format_leaf(val, radix Int, pad UInt, var out &BytesBuilder) Void {
	dbytes := DIGITS.view_bytes()
	var tmp List[UInt8] = []
	var v = val

	while v > 0 {
		tmp.append(dbytes.get((v % radix).to_uint64_wrapping()))
		v /= radix
	}

	while tmp.length() < pad { tmp.append(b'0') }

	if tmp.is_empty() and pad == 0 {
		out.append(b'0')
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

	lo_digits := self.chunks.chunk << ((lvl - 1).to_int_wrapping())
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
	for _z in 0..count { out.append(b'0') }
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
	if s < 0 { out.append(b'-') }

	levels := powers.length()
	writer := Writer(chunks: chunks, powers: powers)
	writer.emit(abs_a, levels, 0, out)
	return out.drain().decode_utf8() or ""
}

/*
Number-theoretic helpers behind `BigInt.is_probable_prime` and `BigInt.mod_sqrt`: Miller-Rabin primality testing and
Tonelli-Shanks square roots modulo an odd prime.
*/

// A value written as `odd * 2^twos`.
type TwoAdic {
	odd BigInt
	twos Int
}

fn is_even(value &BigInt) Bool {
	return (value % msstd_bigint_from_int(2)).sign() == 0
}

// Splits a positive value into its odd part and the power of two that divides it.
fn two_adic(value &BigInt) TwoAdic {
	var odd = value.clone()
	var twos = 0

	while is_even(odd) {
		odd /= msstd_bigint_from_int(2)
		twos += 1
	}

	return TwoAdic(odd: odd, twos: twos)
}

fn small_primes() List[Int] {
	return [
		2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71, 73,
		79, 83, 89, 97
	]
}

fn is_small_prime(n &BigInt) Bool {
	for p in small_primes() {
		if n.compare(msstd_bigint_from_int(p)) == 0 { return true }
	}
	return false
}

fn has_small_factor(n &BigInt) Bool {
	for p in small_primes() {
		if (n % msstd_bigint_from_int(p)).sign() == 0 { return true }
	}
	return false
}

// The first 13 prime bases decide every value below this bound exactly. Above it,
// fixed bases can be fooled by a composite built for them, so the requested rounds
// are repeated with secret random bases.
fn deterministic_bound() BigInt {
	return msstd_bigint_parse("3317044064679887385961981", 10, null).get_or(
		msstd_bigint_from_int(0)
	)
}

export fn bigint_probable_prime(n &BigInt, rounds UInt) Bool {
	if n.compare(msstd_bigint_from_int(2)) < 0 { return false }
	if is_small_prime(n) { return true }
	if has_small_factor(n) { return false }

	parts := two_adic(n - msstd_bigint_from_int(1))
	if not fixed_bases_pass(n, parts, rounds) { return false }
	if n.compare(deterministic_bound()) < 0 { return true }

	return random_bases_pass(n, parts, rounds)
}

fn fixed_bases_pass(n &BigInt, parts &TwoAdic, rounds UInt) Bool {
	primes := small_primes()
	fixed := if rounds < primes.length() { rounds } else { primes.length() }
	for index in 0..fixed {
		if not strong_probable(
			n, msstd_bigint_from_int(primes[index]), parts.odd, parts.twos
		) {
			return false
		}
	}
	return true
}

fn random_bases_pass(n &BigInt, parts &TwoAdic, rounds UInt) Bool {
	for _round in 0..rounds {
		if not strong_probable(n, random_base(n), parts.odd, parts.twos) {
			return false
		}
	}
	return true
}

// One Miller-Rabin round: whether `n` (odd, with n - 1 = odd_part * 2^twos) is a strong
// probable prime to `base`.
fn strong_probable(n, base, odd_part &BigInt, twos Int) Bool {
	one := msstd_bigint_from_int(1)
	minus_one := n - one
	var x = base.pow_mod(odd_part, n).get_or(msstd_bigint_from_int(0))
	if x.compare(one) == 0 or x.compare(minus_one) == 0 { return true }

	for _step in 1..twos {
		x = x * x % n
		if x.compare(minus_one) == 0 { return true }
	}

	return false
}

// A base drawn from operating-system entropy in 2 through n - 2, for n above the
// deterministic bound.
fn random_base(n &BigInt) BigInt {
	size := n.to_hex().length() / 2 + 8
	data := random_bytes(size)
	if data.is_error() {
		panic("is_probable_prime: the operating system entropy source failed")
	}

	var value = msstd_bigint_from_int(0)
	base := msstd_bigint_from_int(256)
	for byte in data.get().values() {
		value = value * base + msstd_bigint_from_int(byte.to_int())
	}

	span := n - msstd_bigint_from_int(3)
	return value % span + msstd_bigint_from_int(2)
}

fn square_times(value &BigInt, times Int, modulus &BigInt) BigInt {
	var result = value % modulus
	for _round in 0..times {
		result = result * result % modulus
	}
	return result
}

// Returns a square root of `value` modulo the odd prime `modulus`, or null when there
// is none. A modulus that is below 3, even, or provably composite is EINVAL.
export fn bigint_mod_sqrt(value, modulus &BigInt) BigInt?! {
	if modulus.compare(msstd_bigint_from_int(3)) < 0 or is_even(modulus) {
		return error(invalid_input())
	}

	target := nonnegative_residue(value, modulus)
	absent BigInt? := null
	if target.sign() == 0 { return ok(msstd_bigint_from_int(0)) }

	half := (modulus - msstd_bigint_from_int(1)) / msstd_bigint_from_int(2)
	if (
		target.pow_mod(half, modulus).get_or(msstd_bigint_from_int(0)).compare(
			msstd_bigint_from_int(1)
		) != 0
	) {
		return ok(absent)
	}

	var root = msstd_bigint_from_int(0)

	if (modulus % msstd_bigint_from_int(4)).compare(msstd_bigint_from_int(3)) == 0 {
		root = target.pow_mod(
			(modulus + msstd_bigint_from_int(1)) / msstd_bigint_from_int(4), modulus
		).get_or(msstd_bigint_from_int(0))
	} else {
		root = tonelli_root(target, modulus)?
	}

	if (root * root % modulus).compare(target) != 0 {
		return error(invalid_input())
	}

	return ok(root)
}

fn nonnegative_residue(value, modulus &BigInt) BigInt {
	reduced := value % modulus
	if reduced.sign() < 0 { return reduced + modulus }

	return reduced
}

// Tonelli-Shanks for a modulus congruent to 1 modulo 4.
fn tonelli_root(target, modulus &BigInt) BigInt! {
	one := msstd_bigint_from_int(1)
	minus_one := modulus - one
	parts := two_adic(minus_one)
	non_residue := find_non_residue(modulus, minus_one / msstd_bigint_from_int(2))?
	var m = parts.twos
	var c = non_residue.pow_mod(parts.odd, modulus).get_or(msstd_bigint_from_int(0))
	var t = target.pow_mod(parts.odd, modulus).get_or(msstd_bigint_from_int(0))
	var root = target.pow_mod(
		(parts.odd + one) / msstd_bigint_from_int(2), modulus
	).get_or(msstd_bigint_from_int(0))

	while t.compare(one) != 0 {
		i := squaring_steps_to_one(t, m, modulus)
		if i == 0 or i >= m {
			return error(invalid_input())
		}

		b := square_times(c, m - i - 1, modulus)
		m = i
		c = b * b % modulus
		t = t * c % modulus
		root = root * b % modulus
	}

	return ok(root)
}

// The smallest count of squarings that takes `t` to one, stopping at `limit`.
fn squaring_steps_to_one(t &BigInt, limit Int, modulus &BigInt) Int {
	var i = 0
	var probe = t.clone()

	while probe.compare(msstd_bigint_from_int(1)) != 0 and i < limit {
		probe = probe * probe % modulus
		i += 1
	}

	return i
}

fn find_non_residue(modulus, half &BigInt) BigInt! {
	one := msstd_bigint_from_int(1)
	minus_one := modulus - one
	var candidate = msstd_bigint_from_int(2)

	while true {
		criterion := candidate.pow_mod(half, modulus)?
		if criterion.compare(minus_one) == 0 { break }

		// A prime gives only +1 or -1 here; any other value proves compositeness.
		if criterion.compare(one) != 0 {
			return error(invalid_input())
		}

		candidate += one
	}

	return ok(candidate)
}
