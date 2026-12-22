+++
title = "SIMD vectors"
weight = 4
+++

# SIMD vectors

`Simd[T, N]` holds `N` numbers of type `T` and works on all of them at once. Use it when the same step runs over many values, such as a distance table or a pixel row. The compiler turns each method into one vector instruction where the machine has one.

`T` is a number type or `Bool`. `N` is a power of two from 2 to 64, and the vector is at most 512 bits, so `Simd[Int16, 32]` is valid and `Simd[Int16, 3]` or `Simd[Float, 16]` is not. A `Simd` is a plain value: it copies, passes by value and has no owner to drop.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn main() Void {
    a := Simd[Int16, 8](fill: 3)
    b := Simd[Int16, 8](fill: 4)
    c := a.add(b).multiply(b)
    print(c.lane(2))

    mask := a.less_lanes(b)
    print(a.select(mask, b).lane(0))
    print(mask.all())
}
```

## Operations

Every operation works lane by lane, and `+ - * / & | ^` and the six comparisons work on two vectors of one type as operators, so `a + b` is `a.add(b)` and `a < b` is `a.less_lanes(b)`. Integer lanes wrap at their width and never fault.

| Method | Result |
| --- | --- |
| `Simd[T, N](fill: x)` | every lane is `x` |
| `add`, `subtract`, `multiply`, `min`, `max` | lane arithmetic; `min` and `max` follow the lane type's signedness |
| `divide` | lane division, for `Float32` and `Float` lanes |
| `negate` | lane negation, for signed integer and float lanes |
| `bit_and`, `bit_or`, `bit_xor`, `bit_not` | lane bit operations, for integer and `Bool` lanes |
| `equal_lanes`, `not_equal_lanes`, `less_lanes`, `less_equal_lanes`, `greater_lanes`, `greater_equal_lanes` | a `Simd[Bool, N]` mask |
| `v.select(mask, other)` | lane `i` of `v` where the mask is true, else lane `i` of `other` |
| `any()`, `all()` | whether some or every mask lane is true |
| `bitmask()` | an `Int` whose bit `i` is set where mask lane `i` is true (integer lanes: not zero); with 64 lanes lane 63 is the sign bit |
| `shift_left(n)`, `shift_right(n)` | every lane shifted by `n` bits, for integer lanes: a right shift of unsigned lanes fills with zeros and of signed lanes with the sign; `n` at or past the lane width shifts every bit out and a negative `n` faults, as `<<` and `>>` do |
| `rotate_lanes(n)` | lane `i` of the result is lane `(i + n) mod N` of the vector; a literal `n` is one shuffle |
| `reverse_lanes()` | the lanes in reverse order |
| `interleave_low(b)`, `interleave_high(b)` | lanes of `self` and `b` alternating, taken from the low or the high half of each |
| `even_lanes(b)`, `odd_lanes(b)` | lanes 0, 2, 4, ... (or 1, 3, 5, ...) of `self` followed by those of `b`: the inverse of interleaving |
| `lane(i)` | one lane; `i` outside 0 to `N - 1` faults |

`a == b` and `a < b` give a `Simd[Bool, N]` mask, not a `Bool`, so `if a == b` is a type error; write `if (a == b).all()`. `/` is for float lanes, and the bit operators for integer and `Bool` lanes. A single value must be filled first: `a + Simd[Int16, 8](fill: 1)`. Unary `-` (signed and float lanes), `~` and `not` (integer and `Bool` lanes) work too: `-a` is `a.negate()`, and `~a` and `not m` are `bit_not()`. Remainder is not defined on vectors, and shifts are the methods `shift_left` and `shift_right`, not operators. Each operator takes exactly the lane types of its method, so `Simd[UInt8, 4]` has `+` but no `-a`.

## Lists

`xs.load(i)` reads `N` elements from `xs` starting at `i`, and `xs.store(i, v)` writes them back. Both fault unless all `N` elements are in the list. `N` comes from the type the result is given:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn main() Void {
    var xs = [1, 2, 3, 4, 5, 6, 7, 8]
    v Simd[Int, 4] := xs.load(2)
    xs.store(0, v.add(Simd[Int, 4](fill: 10)))
    print(xs)
}
```

`data.load(i)` reads `N` bytes of a `Bytes` as a `Simd[UInt8, N]` the same way, so a scan can test 16 or 32 bytes at a time: `(lanes == quote).bitmask()` has a bit set for each byte that is a quote, and `trailing_zeros` of it is the offset of the first. A scan keeps a scalar loop for the last bytes, because a load past the end faults.

Code generic over the lane type bounds it with the type set the method takes (`SimdNumber`, `SimdSigned`, `SimdBits`, `SimdInteger` or `SimdFloat`, imported from `@std/intrinsics.ms`): `fn twice[T SimdNumber, N](v Simd[T, N]) Simd[T, N] { return v + v }`.

A `Simd` cannot cross the native boundary: an `extern fn` rejects it.

## A whole kernel

`bench/perf/simd/main.ms` computes 16 Levenshtein distances in one pass: lane `k` of each row vector is candidate `k`. It is about 16 times faster than the same recurrence one pair at a time. The default target is x86-64 with SSE2, so a 16-lane `Int16` vector is two 128-bit registers.

For a complete byte-scanner and in-place vector scaling recipe, see [SIMD and calling C](../../cookbook/simd-and-c-abi.md).
