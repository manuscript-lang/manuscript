// The random stream and the checked Int arithmetic the fuzz generators share.
import wrapping_add, wrapping_multiply, wrapping_subtract from "@std/math/bits.ms"

export MAX_INT Int := 9223372036854775807
export MIN_INT Int := -9223372036854775807 - 1
GOLDEN Int := -7046029254386353131
MIX_ONE Int := -4658895280553007687
MIX_TWO Int := -7723592293110705685
SEED_XOR Int := -3335678366873096957

export type Rng {
	state Int
}

export fn rng_new(seed Int) Rng {
	return Rng(state: (wrapping_multiply(seed, GOLDEN) ^ SEED_XOR))
}

fn next_u64(var rng &Rng) Int {
	rng.state = wrapping_add(rng.state, GOLDEN)

	z := rng.state
	a := wrapping_multiply(z ^ (z >>> 30), MIX_ONE)
	b := wrapping_multiply(a ^ (a >>> 27), MIX_TWO)
	return b ^ (b >>> 31)
}

// A value in 0..n of the unsigned stream.
export fn below(var rng &Rng, n Int) Int {
	bound := if n < 1 { 1 } else { n }
	z := next_u64(rng)
	if z >= 0 { return z % bound }

	// z as unsigned is 2 * (z >> 1) + (z & 1), which does not fit an Int.
	half := z >>> 1
	low := z - wrapping_multiply(half, 2)
	return (2 * (half % bound) + low) % bound
}

// A random index into a collection of `n` entries.
export fn index_below(var rng &Rng, n UInt) UInt {
	return below(rng, n.to_int() or 0).to_uint64() or 0
}

export fn range(var rng &Rng, low, high Int) Int {
	return low + below(rng, high - low + 1)
}

export fn chance(var rng &Rng, percent Int) Bool {
	return below(rng, 100) < percent
}

export fn pick(var rng &Rng, items &List[String]) String {
	return items[index_below(rng, items.length())].clone()
}

// ---- checked arithmetic ----

export type Checked {
	ok Bool
	value Int
}

export fn checked(value Int) Checked {
	return Checked(ok: true, value: value)
}

export fn overflow() Checked {
	return Checked(ok: false, value: 0)
}

export fn checked_sum(x, y Int) Checked {
	r := wrapping_add(x, y)
	if (x >= 0) == (y >= 0) and (r >= 0) != (x >= 0) { return overflow() }

	return checked(r)
}

export fn checked_difference(x, y Int) Checked {
	r := wrapping_subtract(x, y)
	if (x >= 0) != (y >= 0) and (r >= 0) != (x >= 0) { return overflow() }

	return checked(r)
}

export fn checked_product(x, y Int) Checked {
	if x == 0 or y == 0 { return checked(0) }

	if x == -1 {
		if y == MIN_INT { return overflow() }
		return checked(-y)
	}

	r := wrapping_multiply(x, y)
	if r / x != y { return overflow() }

	return checked(r)
}

export fn checked_quotient(x, y Int) Checked {
	if y == 0 or (x == MIN_INT and y == -1) { return overflow() }
	return checked(x / y)
}

export fn checked_remainder(x, y Int) Checked {
	if y == 0 or (x == MIN_INT and y == -1) { return overflow() }
	return checked(x % y)
}
