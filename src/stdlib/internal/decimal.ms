import Decimal, RoundingMode from "@std/math/decimal.ms"

export extern fn msstd_decimal_compare(left, right Decimal) Int

// Parses `text` into `value`; a nonzero status means the text is not exactly a Decimal.
export extern fn msstd_decimal_parse(text String, var value Decimal) UInt8

export extern fn msstd_decimal_to_string(value Decimal) String

export extern fn msstd_decimal_to_float(value Decimal) Float

export extern fn msstd_decimal_truncate_to_int(value Decimal) Int?

export extern fn msstd_decimal_round(
	value Decimal,
	places Int,
	mode RoundingMode?,
) Decimal!

export extern fn msstd_decimal_to_fixed(
	value Decimal,
	digits Int,
	mode RoundingMode?,
) String!

export extern fn msstd_decimal_add(left, right Decimal) Decimal

export extern fn msstd_decimal_subtract(left, right Decimal) Decimal

export extern fn msstd_decimal_multiply(left, right Decimal) Decimal

export extern fn msstd_decimal_divide(left, right Decimal) Decimal

export extern fn msstd_decimal_negate(value Decimal) Decimal

export extern fn msstd_decimal_from_int(value Int) Decimal
