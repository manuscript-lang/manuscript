import (
	PROP_ALPHABETIC, PROP_LOWERCASE, PROP_MARK, PROP_NUMERIC, PROP_PUNCTUATION,
	PROP_SYMBOL, PROP_UPPERCASE, PROP_WHITESPACE, has_prop, unicode_is_alphanumeric,
	unicode_props
) from "@std/internal/text/utf8.ms"

/*
Tests Unicode scalar values (integers), using the Unicode data tables compiled into the standard library;
the `is_ascii_*`, `is_digit` and `is_hex_digit` checks match ASCII only.
Every predicate returns false for negative values, surrogates and values above U+10FFFF.
Example: `is_alphabetic("é".scalar_at(0))` is true; no case mapping or normalization is applied.
*/

// Tests the Unicode Alphabetic property, including alphabetic combining marks, not only
// letter categories.
export fn is_alphabetic(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 { return is_ascii_letter(scalar) }
	return has_prop(unicode_props(scalar), PROP_ALPHABETIC)
}

// Tests Alphabetic or the Unicode numeric categories Nd, Nl and No.
export fn is_alphanumeric(scalar Int) Bool {
	return unicode_is_alphanumeric(scalar)
}

// Tests numeric categories Nd, Nl and No, including fractions; this is broader than
// decimal digits.
export fn is_numeric(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 { return is_digit(scalar) }
	return has_prop(unicode_props(scalar), PROP_NUMERIC)
}

// Tests the Unicode Lowercase property, including Other_Lowercase characters.
export fn is_lowercase(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 { return scalar >= 97 and scalar <= 122 }
	return has_prop(unicode_props(scalar), PROP_LOWERCASE)
}

// Tests the Unicode Uppercase property, including Other_Uppercase characters.
export fn is_uppercase(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 { return scalar >= 65 and scalar <= 90 }
	return has_prop(unicode_props(scalar), PROP_UPPERCASE)
}

// Tests the Unicode White_Space property; excludes the byte-order mark and zero-width
// space.
export fn is_whitespace(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 {
		return scalar == 32 or (scalar >= 9 and scalar <= 13)
	}
	return has_prop(unicode_props(scalar), PROP_WHITESPACE)
}

// Tests Unicode control characters (general category Cc), excluding format characters
// such as a zero-width joiner.
export fn is_control(scalar Int) Bool {
	return (scalar >= 0 and scalar < 32) or (scalar >= 127 and scalar < 160)
}

// Tests whether the scalar is in the ASCII range U+0000 through U+007F, including
// controls.
export fn is_ascii(scalar Int) Bool {
	return scalar >= 0 and scalar < 128
}

// Reports whether the scalar is a decimal digit `0` to `9`.
export fn is_digit(scalar Int) Bool {
	return scalar >= 48 and scalar <= 57
}

// Reports whether the scalar is an ASCII letter `A` to `Z` or `a` to `z`.
export fn is_ascii_letter(scalar Int) Bool {
	return (scalar >= 65 and scalar <= 90) or (scalar >= 97 and scalar <= 122)
}

// Reports whether the scalar is an ASCII letter or a decimal digit.
export fn is_ascii_alnum(scalar Int) Bool {
	return is_digit(scalar) or is_ascii_letter(scalar)
}

// Reports whether the scalar is a hex digit `0` to `9`, `a` to `f` or `A` to `F`.
export fn is_hex_digit(scalar Int) Bool {
	return (
		is_digit(scalar) or (scalar >= 65 and scalar <= 70)
		or (scalar >= 97 and scalar <= 102)
	)
}

// Reports whether the scalar is punctuation (general category P).
export fn is_punctuation(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 {
		return (
			scalar >= 33 and scalar <= 126 and not is_ascii_alnum(scalar)
			and not is_symbol(scalar)
		)
	}
	return has_prop(unicode_props(scalar), PROP_PUNCTUATION)
}

// Reports whether the scalar is a symbol (general category S).
export fn is_symbol(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 {
		return is_ascii_symbol(scalar)
	}
	return has_prop(unicode_props(scalar), PROP_SYMBOL)
}

// Reports whether the scalar is a combining mark (general category M).
export fn is_mark(scalar Int) Bool {
	if scalar >= 0 and scalar < 128 { return false }
	return has_prop(unicode_props(scalar), PROP_MARK)
}

fn is_ascii_symbol(scalar Int) Bool {
	return (
		scalar == 36 or scalar == 43 or (scalar >= 60 and scalar <= 62) or scalar == 94
		or scalar == 96 or scalar == 124 or scalar == 126
	)
}
