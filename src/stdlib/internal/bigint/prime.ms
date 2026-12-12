// ms: allow_effect ffi
// ms: allow_effect std.random.read

import (
	panic from "@std/core.ms",
	BigInt from "@std/math/math.ms",
	random_bytes from "@std/random.ms",

	msstd_bigint_from_int from "@std/internal/bigint/bigint.ms",
	msstd_bigint_parse from "@std/internal/bigint/text.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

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
