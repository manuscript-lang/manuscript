import (
	panic from "@std/core.ms",
	BigInt,
	big_int_of_int,
	frexp,
	ldexp,
	max,
	parse_big_int,
	parse_int from "@std/math/math.ms",
)

/*
An exact fraction of two arbitrary-precision integers, always in lowest terms with a positive denominator,
so two equal values compare equal with `==`. Arithmetic uses named methods and never rounds.
Build values with `rat`, `rat_of_int`, `rat_of_big_int`, `rat_of_float` or `parse_rat`.
Example: `(parse_rat("1/3")?).add(parse_rat("1/6")?).to_string()` is `"1/2"`.
*/
export opaque type BigRat {
	// The signed numerator in lowest terms.
	num BigInt
	// The positive denominator in lowest terms.
	den BigInt
}

// Returns the numerator, which carries the sign.
fn hold BigRat.numerator() &BigInt {
	return self.num
}

// Returns the positive denominator.
fn hold BigRat.denominator() &BigInt {
	return self.den
}

// Returns an independent copy.
fn BigRat.clone() BigRat {
	return BigRat(num: self.num.clone(), den: self.den.clone())
}

// Returns the exact sum.
fn BigRat.add(other BigRat) BigRat {
	return reduced(self.num * other.den + other.num * self.den, self.den * other.den)
}

// Returns the exact difference.
fn BigRat.subtract(other BigRat) BigRat {
	return reduced(self.num * other.den - other.num * self.den, self.den * other.den)
}

// Returns the exact product.
fn BigRat.multiply(other BigRat) BigRat {
	return reduced(self.num * other.num, self.den * other.den)
}

// Returns the exact quotient; a zero divisor returns EINVAL.
fn BigRat.divide(other BigRat) BigRat! {
	return rat(self.num * other.den, self.den * other.num)
}

// Returns `1 / self`; zero returns EINVAL.
fn BigRat.invert() BigRat! {
	return rat(self.den.clone(), self.num.clone())
}

// Returns the same magnitude with the opposite sign; zero stays zero.
fn BigRat.negate() BigRat {
	return BigRat(num: -self.num, den: self.den.clone())
}

// Returns the absolute value.
fn BigRat.abs() BigRat {
	return BigRat(num: self.num.abs(), den: self.den.clone())
}

// Returns -1, 0 or 1 by sign.
fn BigRat.sign() Int {
	return self.num.sign()
}

// Reports whether the denominator is 1, so the value is a whole number.
fn BigRat.is_integer() Bool {
	return self.den.compare(big(1)) == 0
}

// Returns -1, 0 or 1 as this value is less than, equal to or greater than `other`.
fn BigRat.compare(other BigRat) Int {
	return (self.num * other.den).compare(other.num * self.den)
}

// Returns the lesser value, or this value when they compare equal.
fn BigRat.min(other BigRat) BigRat {
	if other.compare(self) < 0 { return other.clone() }
	return self.clone()
}

// Returns the greater value, or this value when they compare equal.
fn BigRat.max(other BigRat) BigRat {
	if other.compare(self) > 0 { return other.clone() }
	return self.clone()
}

// Returns the exact power. A negative exponent returns the reciprocal power, so zero
// with a negative exponent returns EINVAL. A numerator or denominator above 16777216
// bits returns EOVERFLOW.
fn BigRat.pow(exponent Int) BigRat! {
	// `abs` faults on the minimum Int, so take its magnitude as `max + 1` powers.
	extra := exponent == -9223372036854775807 - 1
	count := if extra { 9223372036854775807 } else { exponent.abs() }
	var top = self.num.pow(count)?
	var bottom = self.den.pow(count)?

	if extra {
		top *= self.num
		bottom *= self.den
	}

	if exponent >= 0 { return ok(BigRat(num: top, den: bottom)) }

	return rat(bottom, top)
}

// Returns the largest integer not greater than this value.
fn BigRat.floor() BigInt {
	return floor_div(self.num, self.den)
}

// Returns the smallest integer not less than this value.
fn BigRat.ceil() BigInt {
	return -floor_div(-self.num, self.den)
}

// Discards the fraction toward zero.
fn BigRat.truncate() BigInt {
	return self.num / self.den
}

// Rounds to the nearest integer; an exact tie rounds away from zero.
fn BigRat.round() BigInt {
	twice := self.num.abs() * big(2) + self.den
	magnitude := twice / (self.den * big(2))
	if self.num.sign() < 0 { return -magnitude }

	return magnitude
}

// Converts to the nearest Float, or null when the magnitude is beyond the Float
// range.
fn BigRat.to_float() Float? {
	parts := div_parts(self.num, self.den, 53)
	return binary_to_float(parts.value, parts.sticky)
}

// Formats in plain decimal notation with exactly `digits` fractional digits, rounding
// ties to even. A negative digit count returns EINVAL; a result that rounds to zero
// has no minus sign.
fn BigRat.to_fixed(digits Int) String! {
	if digits < 0 { return error(Error("bigrat: invalid input", kind: "EINVAL")) }

	scaled := self.num.abs() * pow10(digits)
	var quotient = scaled / self.den
	twice := (scaled % self.den) * big(2)
	order := twice.compare(self.den)
	odd := quotient.bit_and(big(1)).sign() != 0
	if order > 0 or order == 0 and odd {
		quotient += big(1)
	}

	var text = quotient.to_string()

	if digits > 0 {
		text = text.pad_start(digits + 1, "0")

		split_at := text.scalar_length() - digits
		text = f"{text.slice(0, split_at)}.{text.slice(split_at, text.length())}"
	}

	if self.num.sign() < 0 and quotient.sign() != 0 { return ok(f"-{text}") }

	return ok(text)
}

// Formats as `a/b`, or just `a` for an integer; `parse_rat` reads the result back.
fn BigRat.to_string() String {
	if self.is_integer() { return self.num.to_string() }
	return f"{self.num.to_string()}/{self.den.to_string()}"
}

// Returns `numerator / denominator` in lowest terms; a zero denominator returns EINVAL.
export fn rat(numerator, denominator BigInt) BigRat! {
	if denominator.sign() == 0 {
		return error(Error("bigrat: invalid input", kind: "EINVAL"))
	}
	if numerator.sign() == 0 { return ok(BigRat(num: big(0), den: big(1))) }

	return ok(reduced(numerator, denominator))
}

// Returns the integer `value` as a fraction.
export fn rat_of_int(value Int) BigRat {
	return BigRat(num: big(value), den: big(1))
}

// Returns an integer as a fraction.
export fn rat_of_big_int(value BigInt) BigRat {
	return BigRat(num: value.clone(), den: big(1))
}

// Returns the exact value of a Float as a fraction: 1/2 for 0.5, and
// 3602879701896397/36028797018963968 for 0.1, which a Float stores inexactly. Returns
// null for NaN and infinities.
export fn rat_of_float(value Float) BigRat? {
	if not value.is_finite() { return null }
	if value == 0.0 { return rat_of_int(0) }

	parts := frexp(value)
	mantissa := ldexp(parts.fraction, 53).truncate_to_int() or 0
	return rat_of_binary(big(mantissa), parts.exponent - 53)
}

// Returns the exact value `mantissa * 2^exponent`. A result needing more than 16777216
// bits faults.
export fn rat_of_binary(mantissa BigInt, exponent Int) BigRat {
	if exponent >= 0 { return BigRat(num: shl(mantissa, exponent), den: big(1)) }
	return reduced(mantissa.clone(), shl(big(1), -exponent))
}

fn parse_digits(text String) BigInt! {
	value := parse_big(text)
	if value != null { return ok(value) }

	return error(Error("bigrat: invalid data", kind: "EBADMSG"))
}

// Parses `a/b`, an integer, or a decimal with an optional exponent: `3/4`, `-12`,
// `1.25`, `6.02e23`, `5e-3`. A zero denominator returns EINVAL, malformed text EBADMSG
// and an exponent beyond 100000 in magnitude EOVERFLOW.
export fn parse_rat(text String) BigRat! {
	slash := text.split("/")
	if slash.length() > 2 { return error(bad_rat()) }
	if slash.length() == 2 {
		return rat(parse_digits(slash[0])?, parse_digits(slash[1])?)
	}

	return parse_decimal(text)
}

fn bad_rat() Error {
	return Error("bigrat: invalid data", kind: "EBADMSG")
}

// The exponent after the `e` of a decimal, within the supported magnitude.
fn decimal_exponent(parts List[String]) Int! {
	if parts.length() > 2 { return error(bad_rat()) }
	if parts.length() < 2 { return ok(0) }

	// `parse_exponent` takes the one optional sign itself, so a second sign is malformed.
	exponent := parse_exponent(parts[1])?
	if exponent > 100000 or exponent < -100000 {
		return error(Error("bigrat: limit exceeded", kind: "EOVERFLOW"))
	}

	return ok(exponent)
}

// The number of digits after the point of a decimal split at `.`.
fn fraction_digits(point List[String]) Int! {
	if point.length() > 2 { return error(bad_rat()) }
	if point.length() < 2 { return ok(0) }

	// A sign belongs only before the integer digits; joining the halves would hide
	// a misplaced one.
	if point[1].starts_with("+") or point[1].starts_with("-") {
		return error(bad_rat())
	}

	return ok(point[1].scalar_length())
}

// Parses an integer or decimal with an optional exponent.
fn parse_decimal(text String) BigRat! {
	parts := text.lower().split("e")
	exponent := decimal_exponent(parts)?
	point := parts[0].split(".")
	digits := fraction_digits(point)?
	numerator := parse_digits(point.join(""))?
	scale := digits - exponent
	if scale <= 0 { return ok(BigRat(num: numerator * pow10(-scale), den: big(1))) }

	return rat(numerator, pow10(scale))
}

// Keep malformed decimal syntax distinct from an exponent exceeding the integer range.
fn parse_exponent(text String) Int! {
	parsed := parse_int(text, 10)
	if value := parsed { return ok(value) }
	if parsed.err().kind == "ERANGE" {
		return error(Error("bigrat: limit exceeded", kind: "EOVERFLOW"))
	}

	return error(Error("bigrat: invalid data", kind: "EBADMSG"))
}

// The largest supported precision in bits.
export max_big_float_precision Int := 1000000

/*
An arbitrary-precision binary floating-point number, `mantissa * 2^exponent`, whose mantissa holds at most `precision` bits.
Every operation rounds once, to nearest with ties to even, at the larger operand precision, so results are exact
up to that single rounding. Zero is unsigned and there are no infinities or NaN: out-of-domain operations return a Result.
Example: `big_float_of_int(2, 100).sqrt()` returns the square root of two to 100 bits as a Result, and `to_fixed(30)` formats it.
*/
export opaque type BigFloat {
	// The signed integer mantissa, at most `prec` bits; zero when the value is zero.
	mant BigInt
	// The power of two multiplying the mantissa.
	exp Int
	// The precision in bits, 1 through 1000000.
	prec Int
}

// Returns the precision in bits.
fn BigFloat.precision() Int {
	return self.prec
}

// Returns an independent copy.
fn BigFloat.clone() BigFloat {
	return BigFloat(mant: self.mant.clone(), exp: self.exp, prec: self.prec)
}

// Returns this value rounded to `precision` bits; a precision outside 1 through
// 1000000 is a fault.
fn BigFloat.with_precision(precision Int) BigFloat {
	bits := checked(precision)
	return make(round_to(self.mant, self.exp, false, bits), bits)
}

// Returns -1, 0 or 1 by sign.
fn BigFloat.sign() Int {
	return self.mant.sign()
}

// Returns the same magnitude with the opposite sign and unchanged precision; zero
// stays zero.
fn BigFloat.negate() BigFloat {
	return BigFloat(mant: -self.mant, exp: self.exp, prec: self.prec)
}

// Returns the absolute value.
fn BigFloat.abs() BigFloat {
	return BigFloat(mant: self.mant.abs(), exp: self.exp, prec: self.prec)
}

// Returns the sum, rounded once at the larger operand precision.
fn BigFloat.add(other BigFloat) BigFloat {
	bits := larger(self.prec, other.prec)
	if self.mant.sign() == 0 {
		return make(round_to(other.mant, other.exp, false, bits), bits)
	}
	if other.mant.sign() == 0 {
		return make(round_to(self.mant, self.exp, false, bits), bits)
	}

	top_self := self.exp + bit_length(self.mant)
	top_other := other.exp + bit_length(other.mant)
	if top_self - top_other > bits + 2 {
		return make(absorb(self.mant, self.exp, other.mant.sign(), bits), bits)
	}
	if top_other - top_self > bits + 2 {
		return make(absorb(other.mant, other.exp, self.mant.sign(), bits), bits)
	}

	low := smaller(self.exp, other.exp)
	total := shl(self.mant, self.exp - low) + shl(other.mant, other.exp - low)
	return make(round_to(total, low, false, bits), bits)
}

// Returns the difference, rounded once at the larger operand precision.
fn BigFloat.subtract(other BigFloat) BigFloat {
	return self.add(other.negate())
}

// Returns the product, rounded once at the larger operand precision.
fn BigFloat.multiply(other BigFloat) BigFloat {
	bits := larger(self.prec, other.prec)
	return make(
		round_to(self.mant * other.mant, self.exp + other.exp, false, bits), bits
	)
}

// Returns the quotient, rounded once at the larger operand precision; a zero
// divisor returns EINVAL.
fn BigFloat.divide(other BigFloat) BigFloat! {
	if other.mant.sign() == 0 {
		return error(Error("bigfloat: invalid input", kind: "EINVAL"))
	}

	bits := larger(self.prec, other.prec)
	var top = self.mant.clone()
	if other.mant.sign() < 0 {
		top = -top
	}

	quotient := div_round(top, other.mant.abs(), bits)
	return ok(make(
		Binary(mant: quotient.mant.clone(), exp: quotient.exp + self.exp - other.exp),
		bits
	))
}

// Returns the square root rounded once; a negative operand returns EINVAL.
fn BigFloat.sqrt() BigFloat! {
	if self.mant.sign() < 0 {
		return error(Error("bigfloat: invalid input", kind: "EINVAL"))
	}
	if self.mant.sign() == 0 { return ok(self.clone()) }

	var padding = 0
	wanted := 2 * (self.prec + 2)
	if bit_length(self.mant) < wanted {
		padding = wanted - bit_length(self.mant)
	}
	if (self.exp - padding) % 2 != 0 {
		padding += 1
	}

	scaled := shl(self.mant, padding)
	root := scaled.sqrt().get_or(big(0))
	sticky := (root * root).compare(scaled) != 0
	return ok(
		make(
			round_to(root, (self.exp - padding) / 2, sticky, self.prec), self.prec
		)
	)
}

// Returns -1, 0 or 1 as this value is less than, equal to or greater than `other`,
// ignoring precision.
fn BigFloat.compare(other BigFloat) Int {
	if self.mant.sign() != other.mant.sign() {
		return self.mant.sign().compare(other.mant.sign())
	}
	if self.mant.sign() == 0 { return 0 }

	// The leading bit's position orders the magnitudes without aligning them across
	// the exponent gap.
	own_top := self.exp + bit_length(self.mant)
	other_top := other.exp + bit_length(other.mant)
	if own_top != other_top {
		return own_top.compare(other_top) * self.mant.sign()
	}

	low := smaller(self.exp, other.exp)
	return shl(self.mant, self.exp - low).compare(shl(other.mant, other.exp - low))
}

// Returns the lesser value, or this value when they compare equal.
fn BigFloat.min(other BigFloat) BigFloat {
	if other.compare(self) < 0 { return other.clone() }
	return self.clone()
}

// Returns the greater value, or this value when they compare equal.
fn BigFloat.max(other BigFloat) BigFloat {
	if other.compare(self) > 0 { return other.clone() }
	return self.clone()
}

// Returns the exact value as a fraction.
fn BigFloat.to_rat() BigRat {
	return rat_of_binary(self.mant, self.exp)
}

// Discards the fraction toward zero.
fn BigFloat.truncate() BigInt {
	if self.exp >= 0 { return shl(self.mant, self.exp) }

	magnitude := shr(self.mant.abs(), -self.exp)
	if self.mant.sign() < 0 { return -magnitude }

	return magnitude
}

// Converts to the nearest Float, or null when the magnitude is beyond the Float
// range.
fn BigFloat.to_float() Float? {
	return binary_to_float(binary_of(self), false)
}

// Formats in plain decimal notation with exactly `digits` fractional digits, rounding
// ties to even. A negative digit count returns EINVAL.
fn BigFloat.to_fixed(digits Int) String! {
	if text := self.to_rat().to_fixed(digits) { return ok(text) }
	return error(Error("bigfloat: invalid input", kind: "EINVAL"))
}

fn checked(precision Int) Int {
	if precision < 1 or precision > max_big_float_precision {
		panic(f"precision must be 1 through 1000000, got {precision}")
	}
	return precision
}

fn make(move value Binary, precision Int) BigFloat {
	return BigFloat(mant: value.mant, exp: value.exp, prec: precision)
}

fn binary_of(value BigFloat) Binary {
	return Binary(mant: value.mant.clone(), exp: value.exp)
}

// Returns `value` rounded to `precision` bits; a precision outside 1 through 1000000 is
// a fault.
export fn big_float_of_big_int(value BigInt, precision Int) BigFloat {
	bits := checked(precision)
	return make(round_to(value, 0, false, bits), bits)
}

// Returns `value` rounded to `precision` bits; a precision outside 1 through 1000000 is
// a fault.
export fn big_float_of_int(value, precision Int) BigFloat {
	return big_float_of_big_int(big(value), precision)
}

// Returns a Float rounded to `precision` bits (exact when precision is at least 53), or
// null for NaN and infinities.
export fn big_float_of_float(value Float, precision Int) BigFloat? {
	bits := checked(precision)
	if not value.is_finite() { return null }
	if value == 0.0 { return big_float_of_int(0, bits) }

	parts := frexp(value)
	mantissa := ldexp(parts.fraction, 53).truncate_to_int() or 0
	return make(round_to(big(mantissa), parts.exponent - 53, false, bits), bits)
}

// Returns the rational rounded once to `precision` bits.
export fn big_float_of_rat(value BigRat, precision Int) BigFloat {
	bits := checked(precision)
	return make(div_round(value.numerator(), value.denominator(), bits), bits)
}

// Parses an integer or decimal with optional exponent (`2`, `-0.1`, `6.02e23`) and
// rounds once to `precision` bits. Malformed text returns EBADMSG and an exponent
// beyond 100000 in magnitude EOVERFLOW.
export fn parse_big_float(text String, precision Int) BigFloat! {
	bits := checked(precision)
	if text.contains("/") {
		return error(Error("bigfloat: invalid data", kind: "EBADMSG"))
	}

	parsed := parse_rat(text)
	if parsed.is_ok() { return ok(big_float_of_rat(parsed.get(), bits)) }
	if parsed.err().kind == "EOVERFLOW" {
		return error(Error("bigfloat: limit exceeded", kind: "EOVERFLOW"))
	}

	return error(Error("bigfloat: invalid data", kind: "EBADMSG"))
}

fn larger(left, right Int) Int {
	if left >= right { return left }
	return right
}

fn smaller(left, right Int) Int {
	if left <= right { return left }
	return right
}

// Adds a nonzero value too small to reach `prec` bits of `leading`: nudges `leading` by
// a quarter unit toward the small value's sign.
fn absorb(leading BigInt, exp, nudge, prec Int) Binary {
	padding := prec + 4 - bit_length(leading)
	var widened = leading.clone()
	var low = exp

	if padding > 0 {
		widened = shl(leading, padding)
		low = exp - padding
	}

	tilted := shl(widened, 2) + big(nudge)
	return round_to(tilted, low - 2, false, prec)
}

// A binary floating-point value `mant * 2^exp` with a signed integer mantissa.
type Binary {
	mant BigInt
	exp Int
}

fn big(value Int) BigInt {
	return big_int_of_int(value)
}

fn parse_big(text String) BigInt? {
	if value := parse_big_int(text, 10) { return value }
	return null
}

fn shl(value BigInt, count Int) BigInt {
	if result := value.shift_left(count) { return result }

	panic("bigrat: shift count out of range")
}

fn shr(value BigInt, count Int) BigInt {
	if result := value.shift_right(count) { return result }

	panic("bigrat: shift count out of range")
}

fn pow10(count Int) BigInt {
	if result := big_int_of_int(10).pow(count) { return result }

	panic("pow10: negative or oversized exponent")
}

// Returns the number of bits in the magnitude, 0 for zero.
fn bit_length(value BigInt) Int {
	if value.sign() == 0 { return 0 }
	return value.abs().to_binary().length()
}

// Returns the floor of `numerator / denominator` for a positive denominator.
fn floor_div(numerator, denominator BigInt) BigInt {
	quotient := numerator / denominator
	if (numerator % denominator).sign() < 0 { return quotient - big_int_of_int(1) }

	return quotient
}

// Rounds `mant * 2^exp` to `prec` significant bits, ties to even. `sticky` says nonzero
// bits lie below `mant`; when set, `mant` must carry at least `prec + 2` bits so the
// discarded tail can only break a tie upward.
fn round_to(mant BigInt, exp Int, sticky Bool, prec Int) Binary {
	magnitude := mant.abs()
	bits := bit_length(magnitude)
	if bits <= prec { return Binary(mant: mant.clone(), exp: exp) }

	var shift = bits - prec
	var kept = shr(magnitude, shift)
	rest := magnitude - shl(kept, shift)
	order := rest.compare(shl(big_int_of_int(1), shift - 1))
	odd := kept.bit_and(big_int_of_int(1)).sign() != 0

	if order > 0 or order == 0 and (sticky or odd) {
		kept += big_int_of_int(1)

		if bit_length(kept) > prec {
			kept = shr(kept, 1)
			shift += 1
		}
	}

	if mant.sign() < 0 {
		kept = -kept
	}
	return Binary(mant: kept, exp: exp + shift)
}

// A quotient truncated toward zero with at least `prec + 2` bits, and whether a nonzero
// remainder lay below it.
type Quotient {
	value Binary
	sticky Bool
}

fn div_parts(numerator, denominator BigInt, prec Int) Quotient {
	if numerator.sign() == 0 {
		return Quotient(value: Binary(mant: big_int_of_int(0), exp: 0), sticky: false)
	}

	magnitude := numerator.abs()
	shift := max(prec + 2 + bit_length(denominator) - bit_length(magnitude), 0)
	scaled := shl(magnitude, shift)
	var quotient = scaled / denominator
	sticky := (scaled % denominator).sign() != 0
	if numerator.sign() < 0 {
		quotient = -quotient
	}
	return Quotient(value: Binary(mant: quotient, exp: -shift), sticky: sticky)
}

// Divides `numerator` by a positive `denominator`, rounding once to `prec` bits.
fn div_round(numerator, denominator BigInt, prec Int) Binary {
	parts := div_parts(numerator, denominator, prec)
	return round_to(parts.value.mant, parts.value.exp, parts.sticky, prec)
}

// Converts to the nearest Float, or null when the magnitude is beyond the Float range.
// Rounds once, onto the binary64 grid: 53 significant bits for a normal result, fewer
// as the value falls into the subnormal range.
// `sticky` says nonzero bits lie below `value`, which then must carry at least 55 bits.
fn binary_to_float(value Binary, sticky Bool) Float? {
	if value.mant.sign() == 0 { return 0.0 }

	magnitude := value.mant.abs()
	bits := bit_length(magnitude)
	grid := max(value.exp + bits - 1 - 52, -1074)
	exponent := max(value.exp, grid)
	kept := if value.exp < grid {
		shifted_mantissa(magnitude, grid - value.exp, sticky)
	} else {
		magnitude.clone()
	}
	fraction := kept.to_float()
	if fraction == null { return null }

	result := ldexp(fraction, exponent)
	if not result.is_finite() { return null }

	return if value.mant.sign() < 0 { -result } else { result }
}

// `magnitude` shifted right by `shift` bits, rounded to nearest with ties to even; `sticky`
// says nonzero bits lie below it.
fn shifted_mantissa(magnitude BigInt, shift Int, sticky Bool) BigInt {
	if shift > bit_length(magnitude) { return big_int_of_int(0) }

	kept := shr(magnitude, shift)
	rest := magnitude - shl(kept, shift)
	order := rest.compare(shl(big_int_of_int(1), shift - 1))
	odd := kept.bit_and(big_int_of_int(1)).sign() != 0
	if order > 0 or order == 0 and (sticky or odd) { return kept + big_int_of_int(1) }

	return kept
}

// Reduces `numerator / denominator` for a nonzero denominator.
fn reduced(numerator, denominator BigInt) BigRat {
	divisor := numerator.gcd(denominator)
	var top = numerator / divisor
	var bottom = denominator / divisor

	if bottom.sign() < 0 {
		top = -top
		bottom = -bottom
	}

	return BigRat(num: top, den: bottom)
}
