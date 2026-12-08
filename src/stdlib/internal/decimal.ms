import (
	Decimal, RoundingMode from "@std/math/decimal.ms",
	BigInt, big_int_of_int from "@std/math/math.ms",
)

export extern fn msstd_decimal_compare(left, right Decimal) Int

// Parses `text` into `value`; a nonzero status means the text is not exactly a Decimal.
export extern fn msstd_decimal_parse(text String, var value Decimal) UInt8

export extern fn msstd_decimal_to_string(value Decimal) String

export extern fn msstd_decimal_to_float(value Decimal) Float

export extern fn msstd_decimal_add(left, right Decimal) Decimal

export extern fn msstd_decimal_subtract(left, right Decimal) Decimal

export extern fn msstd_decimal_multiply(left, right Decimal) Decimal

export extern fn msstd_decimal_divide(left, right Decimal) Decimal

export extern fn msstd_decimal_negate(value Decimal) Decimal

export extern fn msstd_decimal_from_int(value Int) Decimal

extern fn msstd_decimal_split(value Decimal, var exp Int) BigInt

extern fn msstd_decimal_from_big(hold coeff BigInt, exp Int, var out Decimal) UInt8

fn pow10(n Int) BigInt {
	return big_int_of_int(10).pow(n).get_or(big_int_of_int(1))
}

fn rounds_up(mode RoundingMode, rem_cmp_half Int, odd, neg Bool) Bool {
	match mode {
		RoundingMode.HalfEven => return rem_cmp_half > 0 or (rem_cmp_half == 0 and odd)
		RoundingMode.HalfAwayFromZero => return rem_cmp_half >= 0
		RoundingMode.TowardZero => return false
		RoundingMode.Floor => return neg
		RoundingMode.Ceil => return not neg
	}
}

fn rounded_scaled(hold coeff BigInt, drop Int, mode RoundingMode) BigInt {
	neg := coeff.sign() < 0

	if drop > 34 {
		away := (
			(mode == RoundingMode.Floor and neg)
			or (mode == RoundingMode.Ceil and not neg)
		)
		return big_int_of_int(if away { if neg { -1 } else { 1 } } else { 0 })
	}

	unit := pow10(drop)
	abs_c := coeff.abs()
	var q = abs_c / unit
	rem := abs_c % unit

	if rem.sign() != 0 {
		cmp := (rem * big_int_of_int(2)).compare(unit)
		odd := (q % big_int_of_int(2)).sign() != 0
		if rounds_up(mode, cmp, odd, neg) {
			q += big_int_of_int(1)
		}
	}

	return if neg { -q } else { q }
}

export fn msstd_decimal_truncate_to_int(value Decimal) Int? {
	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	if coeff.sign() == 0 { return 0 }

	if exp >= 0 {
		if exp > 19 { return null }
		return (coeff * pow10(exp)).to_int()
	}

	if -exp > 34 { return 0 }

	return (coeff / pow10(-exp)).to_int()
}

export fn msstd_decimal_round(value Decimal, places Int, mode RoundingMode?) Decimal! {
	if places < -6144 or places > 6176 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	if coeff.sign() == 0 or exp + places >= 0 { return ok(value) }

	m := mode or RoundingMode.HalfEven
	q := rounded_scaled(coeff, -(exp + places), m)
	var out = msstd_decimal_from_int(0)
	if msstd_decimal_from_big(q, -places, out) != 0 {
		return error(Error("value out of range", kind: "ERANGE"))
	}

	return ok(out)
}

export fn msstd_decimal_to_fixed(
	value Decimal,
	digits Int,
	mode RoundingMode?,
) String! {
	if digits < 0 or digits > 6176 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	m := mode or RoundingMode.HalfEven
	var scaled = big_int_of_int(0)

	if coeff.sign() != 0 {
		shift := exp + digits

		if shift >= 0 {
			scaled = coeff * pow10(shift)
		} else {
			scaled = rounded_scaled(coeff, -shift, m)
		}
	}

	neg := scaled.sign() < 0
	raw := scaled.abs().to_string()
	padded := if raw.length() > digits { raw.length() } else { digits + 1 }
	full := "0".repeat(padded - raw.length()) + raw
	body := if digits == 0 {
		full
	} else {
		full.slice(0, padded - digits) + "." + full.slice(padded - digits, padded)
	}
	if neg { return ok("-" + body) }

	return ok(body)
}
