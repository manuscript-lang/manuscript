// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.random.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	base64_encode from "@std/data/encoding.ms",
	wrapping_add, wrapping_multiply, wrapping_subtract from "@std/math/bits.ms",
	cos, log, max_int, min_int, sqrt from "@std/math/math.ms",
	now from "@std/time.ms",

	ms_random_u64 from "@std/internal/abi/crypto.ms",
	entropy_bytes from "@std/internal/crypto/random.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

// Returns a secure integer from the operating system's entropy, at least `min` and
// below `max_exclusive`. When `max_exclusive` is `null`, the upper bound is the
// largest Int. A `min` that is not below the bound returns `EINVAL`.
// ms: effect std.random.read
export fn secure_int(min Int, max_exclusive Int?) Int! {
	max := max_exclusive or max_int
	if min >= max { return error(invalid_input()) }

	return draw_below(min, wrapping_subtract(max, min))
}

/*
Creates a ULID: 26 uppercase Crockford Base32 characters holding the Unix time in milliseconds and 80 random bits.
A ULID made later sorts after an earlier one as a string; two made in the same millisecond sort in random order.
Example: `"01ARZ3NDEKTSV4RRFFQ69G5FAV"`. An entropy failure returns an `Error`.
*/
// ms: effect std.random.read
// ms: effect std.clock.read
export fn ulid() String! {
	moment := now()
	millis := moment.seconds * 1000 + moment.nanos / 1000000
	noise := random_bytes(10)?
	var raw = BytesBuilder()
	for place in 0..6 {
		raw.append(((millis >>> (8 * (5 - place))) & 255).to_uint8_wrapping())
	}
	raw.append_bytes(noise)

	// 128 bits behind two zero bits make exactly 26 five-bit digits.
	alphabet := "0123456789ABCDEFGHJKMNPQRSTVWXYZ".view_bytes()
	packed := raw.build()
	var out = BytesBuilder()
	var pending = 0
	var held = 2

	for i in 0..packed.length() {
		pending = pending * 256 + packed.get(i).to_int()
		held += 8

		while held >= 5 {
			digit := (pending >>> (held - 5)) & 31
			out.append(alphabet.get(digit.to_uint64() or 0))
			held -= 5
			pending = pending & ((1 << held) - 1)
		}
	}

	return ok(out.build().decode_utf8() or "")
}

/*
Returns a random token of `size` bytes as unpadded URL-safe Base64.
The default 32 bytes (256 bits) is 43 characters. Use it for session ids, API keys and password-reset links.
`size` follows `random_bytes`: 0 through 16 MiB, otherwise `EINVAL`.
*/
// ms: effect std.random.read
export fn token(size UInt = 32) String! {
	data := random_bytes(size)?
	return ok(base64_encode(data, url_safe: true, padded: false))
}

// Returns a secure Float at least 0.0 and below 1.0 with 53 random bits from the
// operating system's entropy.
// ms: effect std.random.read
export fn float() Float! {
	bits := draw_below(0, 1 << 53)?
	return ok(bits.to_float() / 9007199254740992.0)
}

// Shuffles the list in place with an unbiased Fisher-Yates shuffle and returns it.
// ms: effect std.random.read
export fn shuffle[T](values List[T]) List[T]! {
	var out = values
	var remaining = out.length()

	while remaining > 1 {
		out.swap(remaining - 1, draw_index(remaining)?)
		remaining -= 1
	}

	return ok(out)
}

// Returns a uniformly chosen item as a view of `values`, or null for an empty list. Use
// `.clone()` to keep it.
// ms: effect std.random.read
export fn choice[T](hold values &List[T]) &T?! {
	if values.is_empty() { return ok(null) }

	at := draw_index(values.length())?
	return ok(values[at])
}

// Returns `count` items chosen uniformly without replacement, in random order, as
// copies; the input is unchanged. A `count` outside 0 through the list length returns
// `EINVAL`.
// ms: effect std.random.read
export fn sample[T Clonable](values &List[T], count UInt) List[T]! {
	if count > values.length() {
		return error(invalid_input())
	}

	var total UInt = 0
	if count != 0 { total = values.length() }

	var order = positions(total)
	var out List[T] = []

	for i in 0..count {
		at := secure_index(i, values.length())?
		order.swap(i, at)
		out.append(values[order[i]].clone())
	}

	return ok(out)
}

// Returns a view of an item chosen with probability proportional to its weight, or null
// for an empty list. `weights` must match `values` in length, hold no negative or
// non-finite weight, and not all be zero; otherwise this returns `EINVAL`.
// ms: effect std.random.read
export fn weighted_choice[T](hold values &List[T], weights &List[Float]) &T?! {
	if values.is_empty() and weights.is_empty() { return ok(null) }

	total := weight_total(values.length(), weights)
	if total == 0.0 { return error(invalid_input()) }

	point := float()?
	return ok(values[weighted_position(weights, point, total)])
}

fn positions(count UInt) List[UInt] {
	return 0..count
}

// A secure position at least `low` and below `high`.
fn secure_index(low, high UInt) UInt! {
	drawn := secure_int(low.to_int() or 0, high.to_int())?
	return ok(drawn.to_uint64() or 0)
}

/*
Returns the total, or zero for an invalid length, weight or all-zero total. An infinite total is
valid when all individual weights are finite; selection scales it before use. A loop rather than
`List.sum`, because the collection extensions cannot be used by modules `math.ms` imports.
*/
fn weight_total(count UInt, weights &List[Float]) Float {
	if weights.length() != count { return 0.0 }

	var total = 0.0

	for weight in weights {
		if not (weight >= 0.0) or not weight.is_finite() { return 0.0 }

		total += weight
	}

	return total
}

// Selects a positive-weight position from a unit draw, keeping ordinary sums on their
// original scale.
fn weighted_position(weights &List[Float], unit_draw, total Float) UInt {
	if not total.is_finite() or total < 2.2250738585072014e-308 {
		return scaled_weighted_position(weights, unit_draw)
	}

	point := unit_draw * total
	var running = 0.0
	var last UInt = 0

	for i in 0..weights.length() {
		if weights[i] > 0.0 {
			running += weights[i]
			last = i
			if point < running { return i }
		}
	}

	return last
}

// A largest-weight scale keeps an overflowing or subnormal total in a safe range,
// without allocation.
fn scaled_weighted_position(weights &List[Float], unit_draw Float) UInt {
	var scale = 0.0
	for weight in weights {
		if weight > scale {
			scale = weight
		}
	}

	total := weights.map(weight => weight / scale).sum()
	point := unit_draw * total
	var running = 0.0
	var last UInt = 0

	for i in 0..weights.length() {
		if weights[i] > 0.0 {
			running += weights[i] / scale
			last = i
			if point < running { return i }
		}
	}

	return last
}

// Returns exactly `count` unpredictable bytes from the operating system. `count` runs
// from 0 through 16 MiB (16777216); a negative or larger count returns `EINVAL` and a
// source failure returns `EIO`. The call observes task cancellation between 64 KiB
// chunks.
// ms: effect std.random.read
export fn random_bytes(count UInt) Bytes! {
	return entropy_bytes(count)
}

/*
A deterministic pseudo-random generator: the same seed always gives the same sequence, on every platform.
It is not secure; use `secure_int`, `float`, `shuffle` and `choice` when the values must be unpredictable.
After `var rng = seeded(1)`, `rng.int(0, 10)` returns the same value on every run.
*/
export opaque type SeededRandom {
	// The SplitMix64 counter, advanced on every draw.
	state Int
}

// Returns the next 64 random bits as a signed Int.
fn var SeededRandom.next_bits() Int {
	self.state = wrapping_add(self.state, -7046029254386353131)

	var z = self.state
	z = wrapping_multiply(z ^ (z >>> 30), -4658895280553007687)
	z = wrapping_multiply(z ^ (z >>> 27), -7723592293110705685)
	return z ^ (z >>> 31)
}

// Returns an Int at least `min` and below `max_exclusive`, uniformly. A `min` not
// below `max_exclusive`, or a range wider than the largest Int, faults.
fn var SeededRandom.int(min, max_exclusive Int) Int {
	if min >= max_exclusive {
		panic("random int: min must be below max_exclusive")
	}

	// Checked before subtracting: `max_exclusive - min` overflows exactly when the
	// range is wider than the largest Int.
	if min < 0 and max_exclusive > max_int + min {
		panic("random int: the range is wider than the largest Int")
	}

	span := max_exclusive - min

	while true {
		bits := self.next_bits() >>> 1
		rest := bits % span

		// Redraw the few values past the last whole multiple of `span`, so every
		// result is equally likely.
		if bits - rest <= max_int - (span - 1) { return min + rest }
	}
}

// Returns a position at least `low` and below `high`, uniformly.
fn var SeededRandom.index(low, high UInt) UInt {
	drawn := self.int(low.to_int() or 0, high.to_int() or 0)
	return drawn.to_uint64() or 0
}

// Returns a Float at least 0.0 and below 1.0 with 53 random bits.
fn var SeededRandom.float() Float {
	bits := self.next_bits() >>> 11
	return bits.to_float() / 9007199254740992.0
}

// Shuffles `values` with an unbiased Fisher-Yates shuffle and returns it.
fn var SeededRandom.shuffle[T](values List[T]) List[T] {
	var out = values
	var remaining = out.length()

	while remaining > 1 {
		out.swap(remaining - 1, self.index(0, remaining))
		remaining -= 1
	}

	return out
}

// Returns a uniformly chosen item, or null for an empty list.
fn var SeededRandom.choice[T](hold values &List[T]) &T? {
	if values.is_empty() { return null }
	return values[self.index(0, values.length())]
}

// Returns `count` items chosen uniformly without replacement, in random order, as
// copies; `values` is unchanged. A `count` outside 0 through the list length
// faults.
fn var SeededRandom.sample[T Clonable](values &List[T], count UInt) List[T] {
	if count > values.length() {
		panic("random sample: count must be from 0 to the list length")
	}

	var total UInt = 0
	if count != 0 { total = values.length() }

	var order = positions(total)
	var out List[T] = []

	for i in 0..count {
		order.swap(i, self.index(i, values.length()))
		out.append(values[order[i]].clone())
	}

	return out
}

// Returns an item chosen with probability proportional to its weight as a view, or
// null for an empty list. `weights` must match `values` in length, hold no negative or
// non-finite weight, and not all be zero; otherwise the result is null.
fn var SeededRandom.weighted_choice[T](hold values &List[T], weights &List[Float]) &T? {
	if values.is_empty() and weights.is_empty() { return null }

	total := weight_total(values.length(), weights)
	if total == 0.0 { return null }

	point := self.float()
	return values[weighted_position(weights, point, total)]
}

// Returns a standard normal Float (mean 0, standard deviation 1) using the
// Box-Muller transform.
fn var SeededRandom.normal() Float {
	radius := sqrt(-2.0 * log(1.0 - self.float()))
	return radius * cos(6.283185307179586 * self.float())
}

// Returns an exponentially distributed Float with rate 1 (mean 1); never negative.
fn var SeededRandom.exponential() Float {
	return -log(1.0 - self.float())
}

// Returns a shuffled list of the positions 0 through `count - 1`.
fn var SeededRandom.permutation(count UInt) List[UInt] {
	return self.shuffle(0..count)
}

// Returns a generator that starts from `seed`. Equal seeds give equal sequences. The
// algorithm is SplitMix64.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import seeded from "@std/random.ms"
//
// var first = seeded(42)
// var second = seeded(42)
// print(first.float() == second.float())  // true
// ```
export fn seeded(seed Int) SeededRandom {
	return SeededRandom(state: seed)
}

// Returns an unbiased integer from `min` up to `min + width`, where `width` is the
// 64-bit pattern of a positive count. Draws 64-bit words shifted to the width's bit
// length and redraws those at or past the width.
fn draw_below(min, width Int) Int! {
	var bits = 0
	var rest = width

	while rest != 0 {
		rest = rest >>> 1
		bits += 1
	}

	shift := 64 - bits

	while true {
		raw := ms_random_u64()?
		n := raw >>> shift

		// Unsigned comparison: flipping the sign bit orders the 64-bit patterns as
		// signed Ints.
		if (n ^ min_int) < (width ^ min_int) {
			return ok(wrapping_add(min, n))
		}
	}
}

// A uniformly chosen position below `count`.
fn draw_index(count UInt) UInt! {
	drawn := draw_below(0, count.to_int() or 0)?
	return ok(drawn.to_uint64() or 0)
}
