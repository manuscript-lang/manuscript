// TOML scalars for the parser (`@std/data/toml.ms`): date and time validation and the
// classification of bare tokens as booleans, numbers and date-times.
import (
	log, parse_float, parse_int, sqrt from "@std/math/math.ms",

	Lexer, invalid_at from "@std/internal/toml_lex.ms",
)

// A parsed value, before it becomes a `TomlValue`.
export enum Scalar {
	StringScalar(value String)
	IntScalar(value Int)
	FloatScalar(value Float)
	BoolScalar(value Bool)
	DateScalar(text String)
}

export fn digits(text, alphabet String) Bool {
	if text == "" { return false }

	var previous = false

	for c in text.split("") {
		if c == "_" {
			if not previous { return false }

			previous = false
		} else {
			if not alphabet.contains(c) { return false }

			previous = true
		}
	}

	return previous
}

fn decimal_digits(text String) Bool {
	return digits(text, "0123456789")
}

fn decimal_part(text String) Bool {
	if not decimal_digits(text) { return false }

	clean := text.replace("_", "")
	return clean == "0" or not clean.starts_with("0")
}

fn date_number(text String, minimum, maximum Int) Bool {
	if not digits(text, "0123456789") or text.contains("_") { return false }
	if value := parse_int(text, 10) { return value >= minimum and value <= maximum }

	return false
}

fn is_leap(year Int) Bool {
	return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)
}

fn days_in_month(year, month Int) Int {
	if month == 2 {
		if is_leap(year) { return 29 }
		return 28
	}

	if month == 4 or month == 6 or month == 9 or month == 11 { return 30 }

	return 31
}

fn date_shape(text String) Bool {
	return (
		text.length() == 10 and text.scalar_length() == 10 and text.view(4, 5) == "-"
		and text.view(7, 8) == "-"
	)
}

export fn date_valid(text String) Bool {
	if not date_shape(text) { return false }

	year := text.slice(0, 4)
	month := text.slice(5, 7)
	day := text.slice(8, 10)
	if not date_number(year, 0, 9999) or not date_number(month, 1, 12) {
		return false
	}

	maximum := days_in_month(year.parse_int() or 0, month.parse_int() or 0)
	return date_number(day, 1, maximum)
}

fn time_shape(text String) Bool {
	return (
		text.length() >= 8 and text.scalar_length() == text.length()
		and text.view(2, 3) == ":" and text.view(5, 6) == ":"
	)
}

fn time_valid(text String) Bool {
	if not time_shape(text) { return false }
	if not date_number(text.slice(0, 2), 0, 23) { return false }
	if not date_number(text.slice(3, 5), 0, 59) { return false }
	if not date_number(text.slice(6, 8), 0, 60) { return false }
	if text.length() == 8 { return true }

	fraction := text.slice(9, text.length())
	return (
		text.view(8, 9) == "." and decimal_digits(fraction)
		and not fraction.contains("_")
	)
}

fn zone_valid(zone String) Bool {
	if zone.length() != 5 or zone.view(2, 3) != ":" { return false }
	if not date_number(zone.slice(0, 2), 0, 23) { return false }

	return date_number(zone.slice(3, 5), 0, 59)
}

// A time of day with an optional `Z` or numeric offset.
fn zoned_time_valid(rest String) Bool {
	if rest.ends_with("Z") or rest.ends_with("z") {
		return time_valid(rest.slice(0, rest.length() - 1))
	}
	if not rest.contains("+") and not rest.contains("-") { return time_valid(rest) }

	var index = rest.index_of("+") or (-1)
	if index < 0 { index = rest.index_of("-") or (-1) }
	if not zone_valid(rest.slice(index + 1, rest.length())) { return false }

	return time_valid(rest.slice(0, index))
}

export fn datetime_valid(text String) Bool {
	if date_valid(text) or time_valid(text) { return true }
	if (
		text.length() < 19 or text.scalar_length() != text.length()
		or not date_valid((text.slice(0, 10)))
	) {
		return false
	}

	separator := text.view(10, 11)
	if separator != "T" and separator != "t" and separator != " " { return false }

	return zoned_time_valid(text.slice(11, text.length()))
}

// The radix a `0x`, `0o` or `0b` prefix selects; 10 without one.
fn radix_of(clean String) Int {
	if clean.starts_with("0x") { return 16 }
	if clean.starts_with("0o") { return 8 }
	if clean.starts_with("0b") { return 2 }

	return 10
}

fn alphabet_of(radix Int) String {
	if radix == 16 { return "0123456789abcdefABCDEF" }
	if radix == 8 { return "01234567" }
	if radix == 2 { return "01" }

	return "0123456789"
}

// A prefixed integer such as `0xFF`; `clean` has no sign, which these may not carry.
fn prefixed_int(lex Lexer, clean String, signed Bool, at Int) Scalar! {
	radix := radix_of(clean)
	body := clean.slice(2, clean.length())
	if signed or not digits(body, alphabet_of(radix)) {
		return error(invalid_at(lex, at, "invalid integer"))
	}
	if value := parse_int(body.replace("_", ""), radix) {
		return ok(Scalar.IntScalar(value))
	}

	return error(invalid_at(lex, at, "integer out of range"))
}

fn check_exponent(lex Lexer, exponent String, at Int) Void! {
	var digits_text = exponent.clone()
	if digits_text.starts_with("+") or digits_text.starts_with("-") {
		digits_text = digits_text.slice(1, digits_text.length())
	}
	if not decimal_digits(digits_text) {
		return error(invalid_at(lex, at, "invalid exponent"))
	}
}

fn check_mantissa(lex Lexer, mantissa String, at Int) Void! {
	fraction := mantissa.split(".")
	if fraction.length() > 2 or not decimal_part(fraction.first().clone() or "") {
		return error(invalid_at(lex, at, "invalid float"))
	}
	if fraction.length() == 2 and not decimal_digits(fraction[1]) {
		return error(invalid_at(lex, at, "invalid fraction"))
	}
}

// Checks the shape of a float token that is not `inf` or `nan`.
fn check_float(lex Lexer, clean String, at Int) Void! {
	parts := clean.lower().split("e")
	if parts.length() > 2 { return error(invalid_at(lex, at, "invalid float")) }

	if parts.length() == 2 { check_exponent(lex, parts[1], at)? }
	return check_mantissa(lex, parts.first().clone() or "", at)
}

fn float_scalar(lex Lexer, text, clean String, at Int) Scalar! {
	if clean == "inf" {
		var infinity = -log(0.0)
		if text.starts_with("-") { infinity = -infinity }
		return ok(Scalar.FloatScalar(infinity))
	}

	if clean == "nan" { return ok(Scalar.FloatScalar(sqrt((-1.0)))) }

	check_float(lex, clean, at)?
	if value := parse_float(text.replace("_", "")) {
		return ok(Scalar.FloatScalar(value))
	}

	return error(invalid_at(lex, at, "float out of range"))
}

fn is_float_text(clean String) Bool {
	return (
		clean == "inf" or clean == "nan" or clean.contains(".") or clean.contains("e")
		or clean.contains("E")
	)
}

// Bare words such as True, yes, or abc are not numbers, even when they contain an e.
fn number_start(clean String) Bool {
	if clean == "inf" or clean == "nan" { return true }

	first := clean.scalar_at(0, -1)
	return first >= 48 and first <= 57
}

fn decimal_int(lex Lexer, text, clean String, at Int) Scalar! {
	if not decimal_part(clean) { return error(invalid_at(lex, at, "invalid value")) }
	if value := parse_int(text.replace("_", ""), 10) {
		return ok(Scalar.IntScalar(value))
	}

	return error(invalid_at(lex, at, "integer out of range"))
}

// Classifies a bare token. Errors are reported at byte offset `at`.
export fn classify(lex Lexer, text String, at Int) Scalar! {
	if text == "true" { return ok(Scalar.BoolScalar(true)) }
	if text == "false" { return ok(Scalar.BoolScalar(false)) }
	if datetime_valid(text) { return ok(Scalar.DateScalar(text.clone())) }

	signed := text.starts_with("+") or text.starts_with("-")
	clean := if signed {
		text.slice(1, text.length())
	} else {
		text.clone()
	}
	if radix_of(clean) != 10 { return prefixed_int(lex, clean, signed, at) }
	if not number_start(clean) { return error(invalid_at(lex, at, "invalid value")) }
	if is_float_text(clean) { return float_scalar(lex, text, clean, at) }

	return decimal_int(lex, text, clean, at)
}
