// The primitive types and their built-in methods, which the compiler lowers natively.

import (
	Bytes from "@std/bytes.ms",
	Decimal from "@std/math/decimal.ms",
)

// The primitive types, declared once so their documentation lives here and editors can
// jump to them. Each name still resolves to the built-in type. The methods follow their
// type; the compiler lowers them as native operations.

// Boolean truth values true and false; conditions require this type.
extern type Bool

// Signed whole numbers with checked arithmetic; overflow and division by zero fault.
extern type Int

// Returns the same value. `Int64` is another name for `Int` while `Int` is 64 bits
// wide.
fn Int.to_int64() Int64 { ... }

// Converts to Int; every value fits, so no check is needed.
fn Int.to_int() Int { ... }

// Converts to Int8, or returns null when the value is outside Int8's range.
fn Int.to_int8() Int8? { ... }

// Converts to Int8, keeping the low bits: a value outside its range wraps.
fn Int.to_int8_wrapping() Int8 { ... }

// Converts to Int16, or returns null when the value is outside Int16's range.
fn Int.to_int16() Int16? { ... }

// Converts to Int16, keeping the low bits: a value outside its range wraps.
fn Int.to_int16_wrapping() Int16 { ... }

// Converts to Int32, or returns null when the value is outside Int32's range.
fn Int.to_int32() Int32? { ... }

// Converts to Int32, keeping the low bits: a value outside its range wraps.
fn Int.to_int32_wrapping() Int32 { ... }

// Converts to UInt8, or returns null when the value is outside UInt8's range.
fn Int.to_uint8() UInt8? { ... }

// Converts to UInt8, keeping the low bits: a value outside its range wraps.
fn Int.to_uint8_wrapping() UInt8 { ... }

// Converts to UInt16, or returns null when the value is outside UInt16's range.
fn Int.to_uint16() UInt16? { ... }

// Converts to UInt16, keeping the low bits: a value outside its range wraps.
fn Int.to_uint16_wrapping() UInt16 { ... }

// Converts to UInt32, or returns null when the value is outside UInt32's range.
fn Int.to_uint32() UInt32? { ... }

// Converts to UInt32, keeping the low bits: a value outside its range wraps.
fn Int.to_uint32_wrapping() UInt32 { ... }

// Converts to UInt64, or returns null when the value is negative.
fn Int.to_uint64() UInt64? { ... }

// Converts to UInt64, keeping the low bits: a value outside its range wraps.
fn Int.to_uint64_wrapping() UInt64 { ... }

// Binary floating-point values, including signed zero, infinities and NaN.
extern type Float

// Formats with `precision` significant digits, from 1 to 100, keeping trailing
// zeros; a count outside 1..100 faults.
fn Float.to_precision(precision Int) String { ... }

// Formats in scientific notation with `digits` fractional digits, from 0 to 100; a
// count outside 0..100 faults.
fn Float.to_exponential(digits Int) String { ... }

// Formats with `digits` fractional digits, from 0 to 100; a magnitude of 1e21 or
// more uses the ordinary round-trip notation. A count outside 0..100 faults.
// Rounding is binary64 round half to even.
// Example: `3.14159.to_fixed(2)` is `"3.14"`.
fn Float.to_fixed(digits Int) String { ... }

// Returns the shortest round-trip representation, including NaN and signed
// infinities.
fn Float.to_string() String { ... }

// Tests whether the value is NaN.
fn Float.is_nan() Bool { ... }

// Tests whether the value is neither NaN nor an infinity.
fn Float.is_finite() Bool { ... }

// Returns -1, 0 or 1 in a total order: -0.0 equals 0.0, and NaN is equal to NaN and
// greater than every other value, including +Inf.
fn Float.compare(other Float) Int { ... }

// Returns the absolute value; NaN stays NaN and -0.0 becomes 0.0.
fn Float.abs() Float { ... }

// Returns -1.0 or 1.0 by sign; zeros and NaN are returned unchanged.
fn Float.sign() Float { ... }

// Truncates toward zero, or returns null for nonfinite values or Int overflow.
fn Float.truncate_to_int() Int? { ... }

// Converts to Float32, rounding to the nearest binary32 value. A finite value too
// large for Float32 returns null instead of becoming infinity; NaN and infinities
// convert unchanged.
fn Float.to_float32() Float32? { ... }

// Signed 8-bit whole numbers (-128 to 127); arithmetic faults when the result leaves
// the range.
extern type Int8

// Converts to Int16; every value fits, so no check is needed.
fn Int8.to_int16() Int16 { ... }

// Converts to Int32; every value fits, so no check is needed.
fn Int8.to_int32() Int32 { ... }

// Converts to Int64; every value fits, so no check is needed.
fn Int8.to_int64() Int64 { ... }

// Converts to Int; every value fits, so no check is needed.
fn Int8.to_int() Int { ... }

// Signed 16-bit whole numbers (-32768 to 32767); arithmetic faults when the result
// leaves the range.
extern type Int16

// Converts to Int8, or returns null when the value is outside Int8's range.
fn Int16.to_int8() Int8? { ... }

// Converts to Int8, keeping the low bits: a value outside its range wraps.
fn Int16.to_int8_wrapping() Int8 { ... }

// Converts to Int64; every value fits, so no check is needed.
fn Int16.to_int64() Int64 { ... }

// Converts to Int; every value fits, so no check is needed.
fn Int16.to_int() Int { ... }

// Signed 32-bit whole numbers (-2147483648 to 2147483647); arithmetic faults when the
// result leaves the range.
extern type Int32

// Converts to Int8, or returns null when the value is outside Int8's range.
fn Int32.to_int8() Int8? { ... }

// Converts to Int8, keeping the low bits: a value outside its range wraps.
fn Int32.to_int8_wrapping() Int8 { ... }

// Converts to Int16, or returns null when the value is outside Int16's range.
fn Int32.to_int16() Int16? { ... }

// Converts to Int16, keeping the low bits: a value outside its range wraps.
fn Int32.to_int16_wrapping() Int16 { ... }

// Converts to Int64; every value fits, so no check is needed.
fn Int32.to_int64() Int64 { ... }

// Converts to Int; every value fits, so no check is needed.
fn Int32.to_int() Int { ... }

// Signed 64-bit whole numbers; the same type as Int while Int is 64 bits wide.
extern type Int64

// Unsigned 8-bit whole numbers (0 to 255); arithmetic faults when the result leaves the
// range.
extern type UInt8

// Converts to Int; every value fits, so no check is needed.
fn UInt8.to_int() Int { ... }

// Converts to UInt64; every value fits, so no check is needed.
fn UInt8.to_uint64() UInt64 { ... }

// Unsigned 16-bit whole numbers (0 to 65535); arithmetic faults when the result leaves
// the range.
extern type UInt16

// Converts to Int; every value fits, so no check is needed.
fn UInt16.to_int() Int { ... }

// Converts to UInt8, or returns null when the value is outside UInt8's range.
fn UInt16.to_uint8() UInt8? { ... }

// Converts to UInt8, keeping the low bits: a value outside its range wraps.
fn UInt16.to_uint8_wrapping() UInt8 { ... }

// Converts to UInt64; every value fits, so no check is needed.
fn UInt16.to_uint64() UInt64 { ... }

// Unsigned 32-bit whole numbers (0 to 4294967295); arithmetic faults when the result
// leaves the range.
extern type UInt32

// Converts to Int32, or returns null when the value is outside Int32's range.
fn UInt32.to_int32() Int32? { ... }

// Converts to Int32, keeping the low bits: a value outside its range wraps.
fn UInt32.to_int32_wrapping() Int32 { ... }

// Converts to Int64; every value fits, so no check is needed.
fn UInt32.to_int64() Int64 { ... }

// Converts to Int; every value fits, so no check is needed.
fn UInt32.to_int() Int { ... }

// Converts to UInt64; every value fits, so no check is needed.
fn UInt32.to_uint64() UInt64 { ... }

// Unsigned 64-bit whole numbers (0 to 18446744073709551615); arithmetic faults when the
// result leaves the range.
extern type UInt64

// Converts to Int, or returns null when the value is above Int's maximum.
fn UInt64.to_int() Int? { ... }

// Converts to Int, keeping the low bits: a value outside its range wraps.
fn UInt64.to_int_wrapping() Int { ... }

// Converts to UInt8, or returns null when the value is outside UInt8's range.
fn UInt64.to_uint8() UInt8? { ... }

// Converts to UInt8, keeping the low bits: a value outside its range wraps.
fn UInt64.to_uint8_wrapping() UInt8 { ... }

// Converts to UInt16, or returns null when the value is outside UInt16's range.
fn UInt64.to_uint16() UInt16? { ... }

// Converts to UInt16, keeping the low bits: a value outside its range wraps.
fn UInt64.to_uint16_wrapping() UInt16 { ... }

// Converts to UInt32, or returns null when the value is outside UInt32's range.
fn UInt64.to_uint32() UInt32? { ... }

// Converts to UInt32, keeping the low bits: a value outside its range wraps.
fn UInt64.to_uint32_wrapping() UInt32 { ... }

// Unsigned 64-bit whole numbers; the same type as UInt64. Lengths, counts, capacities
// and indexes use it.
extern type UInt

// Binary32 floating-point values; each operation rounds to binary32, and literals need
// a Float32 type to adopt it.
extern type Float32

// Tests whether the value is NaN.
fn Float32.is_nan() Bool { ... }

// Tests whether the value is neither NaN nor an infinity.
fn Float32.is_finite() Bool { ... }

// Returns -1, 0 or 1 in a total order: -0.0 equals 0.0, and NaN is equal to NaN and
// greater than every other value, including +Inf.
fn Float32.compare(other Float32) Int { ... }

// Returns the absolute value; NaN stays NaN and -0.0 becomes 0.0.
fn Float32.abs() Float32 { ... }

// Returns -1.0 or 1.0 by sign; zeros and NaN are returned unchanged.
fn Float32.sign() Float32 { ... }

// Truncates toward zero, or returns null for nonfinite values or Int overflow.
fn Float32.truncate_to_int() Int? { ... }

// Converts to Float; every Float32 converts exactly.
fn Float32.to_float() Float { ... }

// Converts to Float64; every Float32 converts exactly.
fn Float32.to_float64() Float64 { ... }

// Binary64 floating-point values; the same type as Float.
extern type Float64

// UTF-8 text addressed by byte offsets; length is bytes, scalar_length counts Unicode
// scalars, and chars() walks scalars. Every offset a method returns starts a scalar,
// and methods named `scalar_*` count Unicode scalar values and scan the text.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// text := "  Hello, World  "
// print(text.trim().lower())          // hello, world
// print("a,b,c".split(",").length())  // 3
// print("a-b".replace("-", "+"))      // a+b
// print("hello".slice(1, 3))          // el
// ```
extern type String

// The UTF-8 byte length, in constant time.
fn String.length() UInt { ... }

// Reports whether the text contains no bytes.
fn String.is_empty() Bool { ... }

// Returns a list with one String for each Unicode scalar, in order. The result
// borrows the receiver: use it in place, or `.clone()` it to keep it.
fn hold String.chars() List[&String] { ... }

// Returns -1, 0 or 1 in lexical scalar order, without locale or normalization.
fn String.compare(other &String) Int { ... }

// Splits at LF and CRLF, keeping interior empty lines and any standalone CR.
// Text that ends in a newline yields no extra empty item, and empty text returns
// an empty list. The result borrows the receiver: use it in place, or `.clone()`
// it to keep it.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// for line in "one\ntwo\n".lines() {
//     print(line)
// }
// ```
fn hold String.lines() List[&String] { ... }

// Concatenates text without changing either operand.
fn String.concat(other &String) String { ... }

// Tests whether the exact text occurs, without normalization.
fn String.contains(value &String) Bool { ... }

// Tests whether the receiver ends with this exact suffix.
fn String.ends_with(suffix &String) Bool { ... }

// Returns the text in full Unicode lowercase, independent of locale. The scalar
// length can change.
fn String.lower() String { ... }

// Repeats the text `count` times. A count of zero, or empty text, gives
// empty text. Output beyond the string limit faults, as `concat` does.
fn String.repeat(count UInt) String { ... }

/*
Replaces every nonoverlapping occurrence of `old`, scanning left to right; inserted text is not rescanned.
An empty `old` matches at each scalar boundary, so `"ab".replace("", "-")` is `"-a-b-"`.
Output beyond the string limit faults, as `concat` does; use `Regex.replace_all` for a bounded replacement.
*/
fn String.replace(old, new &String) String { ... }

// Counts the Unicode scalar values by scanning the text.
fn String.scalar_length() UInt { ... }

// Splits at every exact separator, keeping empty pieces. Empty text with a nonempty
// separator yields `[""]`; an empty separator splits into scalars. The pieces
// borrow the receiver: use them in place, or `.clone()` the result to keep it.
fn hold String.split(separator &String) List[&String] { ... }

// Tests whether the receiver begins with this exact prefix.
fn String.starts_with(prefix &String) Bool { ... }

// Returns the text in full Unicode uppercase, independent of locale. The scalar
// length can change.
fn String.upper() String { ... }

// Returns the Unicode scalar value that starts at byte `offset`. An offset outside
// the text or inside a scalar returns `default`, and without one raises a fault.
fn String.scalar_at(offset UInt, default Int?) Int { ... }

// Copies the bytes [start, end). Bounds outside the text clamp to it, and a start
// at or past the end gives `""`. A bound inside a scalar moves inward (start
// forward, end backward), so the result is always whole characters. The call never
// fails and leaves the receiver unchanged.
fn String.slice(start, end UInt) String { ... }

// Borrows the bytes [start, end) of the receiver without copying; negative bounds
// are relative to the end. Bounds outside 0 <= start <= end <= length(), or inside
// a scalar, raise a fault. Like `Bytes.view`, the result borrows the receiver,
// which cannot change while the view is used; `.clone()` keeps the text. Use
// `slice` for a copy.
fn hold String.view(start, end UInt) &String { ... }

// Encodes the string as UTF-8 bytes. A heap string that dies at the call hands
// over its buffer instead of copying.
fn String.to_bytes() Bytes { ... }

// Parses signed ASCII decimal digits; invalid text or Int overflow returns null.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// count := "42".parse_int()
// if count != null {
//     print(count + 1)  // 43
// }
// ```
fn String.parse_int() Int? { ... }

// Parses an optional sign, digits, an optional fraction and exponent, or `NaN`,
// `Infinity`, `+Infinity` and `-Infinity`; invalid or out-of-range text returns null.
fn String.parse_float() Float? { ... }

// The single value void, used when an operation returns no useful payload.
extern type Void

// The return type of computations that cannot return a value, such as panic.
extern type Never

// `Array[T, N]` holds exactly `N` values of `T` inline, with no heap allocation. An
// expected `Array` type turns a list literal with exactly `N` elements into an array.
extern type Array

// `Simd[T, N]` is a vector of exactly `N` lanes of `T` held in one register. `T` is a number type or `Bool`, and `N` is a
// power of two from 2 to 64 with at most 512 bits in all. Every operation works on all
// lanes at once.
extern type Simd

// The lane types of a `Simd` that do arithmetic and ordering: every number type.
export type SimdNumber = Int | Int8 | Int16 | Int32 | UInt8 | UInt16 | UInt32 | UInt64 | Float32 | Float
// The lane types of a `Simd` that negates: the signed integers and the floats.
export type SimdSigned = Int | Int8 | Int16 | Int32 | Float32 | Float
// The lane types of a `Simd` with bit operations: the integers and `Bool`.
export type SimdBits = Int | Int8 | Int16 | Int32 | UInt8 | UInt16 | UInt32 | UInt64 | Bool
// The lane types of a `Simd` that divides: the float types.
export type SimdFloat = Float32 | Float
// The lane types of a `Simd` that shifts: the integers.
export type SimdInteger = Int | Int8 | Int16 | Int32 | UInt8 | UInt16 | UInt32 | UInt64

// Adds lane by lane. Integer lanes wrap around instead of faulting, so a vector add
// never stops the program.
fn Simd[T SimdNumber, N].add(other Simd[T, N]) Simd[T, N] { ... }

// Subtracts lane by lane. Integer lanes wrap around instead of faulting.
fn Simd[T SimdNumber, N].subtract(other Simd[T, N]) Simd[T, N] { ... }

// Multiplies lane by lane. Integer lanes wrap around instead of faulting.
fn Simd[T SimdNumber, N].multiply(other Simd[T, N]) Simd[T, N] { ... }

// Divides lane by lane. Only float lanes divide: a vector of integers has no lane-wise
// division.
fn Simd[T SimdFloat, N].divide(other Simd[T, N]) Simd[T, N] { ... }

// The smaller of each pair of lanes.
fn Simd[T SimdNumber, N].min(other Simd[T, N]) Simd[T, N] { ... }

// The larger of each pair of lanes.
fn Simd[T SimdNumber, N].max(other Simd[T, N]) Simd[T, N] { ... }

// Keeps the bits both lanes have set. On `Bool` lanes: both are true.
fn Simd[T SimdBits, N].bit_and(other Simd[T, N]) Simd[T, N] { ... }

// Keeps the bits either lane has set. On `Bool` lanes: either is true.
fn Simd[T SimdBits, N].bit_or(other Simd[T, N]) Simd[T, N] { ... }

// Keeps the bits exactly one lane has set. On `Bool` lanes: exactly one is true.
fn Simd[T SimdBits, N].bit_xor(other Simd[T, N]) Simd[T, N] { ... }

// Negates every lane, wrapping at the lane width. Unsigned lanes have no negation.
fn Simd[T SimdSigned, N].negate() Simd[T, N] { ... }

// Flips every bit. On `Bool` lanes: true becomes false and false becomes true.
fn Simd[T SimdBits, N].bit_not() Simd[T, N] { ... }

// Compares lane by lane: each lane of the result is true where the two lanes are equal.
fn Simd[T SimdNumber, N].equal_lanes(other Simd[T, N]) Simd[Bool, N] { ... }

// Compares lane by lane: each lane of the result is true where the two lanes differ.
fn Simd[T SimdNumber, N].not_equal_lanes(other Simd[T, N]) Simd[Bool, N] { ... }

// Compares lane by lane: each lane of the result is true where this lane is smaller.
fn Simd[T SimdNumber, N].less_lanes(other Simd[T, N]) Simd[Bool, N] { ... }

// Compares lane by lane: each lane of the result is true where this lane is smaller or
// equal.
fn Simd[T SimdNumber, N].less_equal_lanes(other Simd[T, N]) Simd[Bool, N] { ... }

// Compares lane by lane: each lane of the result is true where this lane is larger.
fn Simd[T SimdNumber, N].greater_lanes(other Simd[T, N]) Simd[Bool, N] { ... }

// Compares lane by lane: each lane of the result is true where this lane is larger or
// equal.
fn Simd[T SimdNumber, N].greater_equal_lanes(other Simd[T, N]) Simd[Bool, N] { ... }

// Picks each lane from this vector where `mask` is true and from `other` where it is
// false.
fn Simd[T, N].select(mask Simd[Bool, N], other Simd[T, N]) Simd[T, N] { ... }

// Whether some lane is true, or for integer lanes some lane is not zero.
fn Simd[T SimdBits, N].any() Bool { ... }

// Whether every lane is true, or for integer lanes every lane is not zero.
fn Simd[T SimdBits, N].all() Bool { ... }

// Bit `i` of the result is set where lane `i` is true, or for integer lanes not zero;
// with 64 lanes the last lane is the sign bit. With `trailing_zeros` it finds the first
// matching lane of a comparison.
fn Simd[T SimdBits, N].bitmask() Int { ... }

// Shifts every lane left by `count` bits and drops the bits shifted out. A `count` of
// the lane width or more gives zero and a negative `count` faults, as `<<` does.
fn Simd[T SimdInteger, N].shift_left(count Int) Simd[T, N] { ... }

// Shifts every lane right by `count` bits: logically for unsigned lanes, and for signed
// lanes copying the sign bit. A `count` of the lane width or more gives zero (or the
// sign bit for a negative signed lane) and a negative `count` faults, as `>>` does.
fn Simd[T SimdInteger, N].shift_right(count Int) Simd[T, N] { ... }

// Rotates the lanes toward lane 0: lane `i` of the result is lane `i + count` of this
// vector, wrapping around. `count` is taken modulo `N`, so a negative count rotates the
// other way. A written count compiles to one shuffle.
fn Simd[T, N].rotate_lanes(count Int) Simd[T, N] { ... }

// The lanes in reverse order.
fn Simd[T, N].reverse_lanes() Simd[T, N] { ... }

// The low halves of the two vectors interleaved: lane 0 of this, lane 0 of `other`,
// lane 1 of this, lane 1 of `other`, and so on for the first `N / 2` lanes of each.
fn Simd[T, N].interleave_low(other Simd[T, N]) Simd[T, N] { ... }

// The high halves of the two vectors interleaved, as `interleave_low` does for the low
// halves.
fn Simd[T, N].interleave_high(other Simd[T, N]) Simd[T, N] { ... }

// The even lanes (0, 2, 4, ...) of this vector followed by those of `other`: the
// inverse of `interleave_low` and `interleave_high` taken together.
fn Simd[T, N].even_lanes(other Simd[T, N]) Simd[T, N] { ... }

// The odd lanes (1, 3, 5, ...) of this vector followed by those of `other`.
fn Simd[T, N].odd_lanes(other Simd[T, N]) Simd[T, N] { ... }

// The lane at `index`; an index outside 0 to N - 1 faults.
fn Simd[T, N].lane(index Int) T { ... }

// Every value has this operation, including unconstrained type parameters.
interface ValueOperations {
	fn to_string() String
}

// Data values have a deep `clone` that returns the receiver's own type.
interface CloneOperations[T] {
	fn clone() T
}

// The integer types that share the operations of `IntegerOperations` and
// `SignedIntegerOperations`; the checker adds an interface's operations to each type
// its type parameter's bound lists.
type IntegerTypes = Int | Int8 | Int16 | Int32 | UInt8 | UInt16 | UInt32 | UInt64
type SignedIntegerTypes = Int | Int8 | Int16 | Int32

/*
Operations shared by every integer type (`Int` and the sized signed and unsigned integers); `T` is the receiver type.
Each integer type's own `<Type>Operations` interface adds only its conversions to other integer types.
*/
interface IntegerOperations[T IntegerTypes] {
	// Formats the integer in a radix from 2 through 36 using lowercase digits and a
	// leading `-` for negatives, or null when the radix is outside 2 through 36.
	fn to_string_radix(radix Int) String?
	// Formats the integer in base 16 using lowercase digits and a leading `-` for
	// negatives, as `to_string_radix(16)` does; it cannot fail.
	fn to_hex() String
	// Formats the integer in base 2 with a leading `-` for negatives, as
	// `to_string_radix(2)` does; it cannot fail.
	fn to_binary() String
	// Converts to the nearest Float; integers beyond 2^53 in magnitude can lose
	// low-order digits.
	fn to_float() Float
	// Converts to the exactly equal Decimal; no rounding occurs.
	fn to_decimal() Decimal
	// Returns -1, 0 or 1 as this value is less than, equal to or greater than `other`.
	fn compare(other &T) Int
	// Converts to Float32, rounding to the nearest binary32 value.
	fn to_float32() Float32
}

// Operations shared by the signed integer types (`Int`, `Int8`, `Int16`, `Int32`).
interface SignedIntegerOperations[T SignedIntegerTypes] {
	// Returns the absolute value; the most negative value has none and faults like any
	// overflow.
	fn abs() T
	// Returns -1, 0 or 1 as this value is negative, zero or positive.
	fn sign() Int
}
