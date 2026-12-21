// The C library's math functions, called by their C names. `@std/math/math.ms` imports
// each under a
// `libm_` name, because it declares Manuscript functions of the same names.
import CInt, Ptr from "@std/c.ms"

export extern fn frexp(value Float, exp Ptr[CInt]) Float

export extern fn ldexp(fraction Float, exponent CInt) Float

export extern fn modf(value Float, integer Ptr[Float]) Float

export extern fn remainder(left, right Float) Float

export extern fn exp2(value Float) Float

export extern fn rint(value Float) Float

export extern fn copysign(value, sign Float) Float

export extern fn nextafter(value, toward Float) Float

export extern fn fma(left, right, addend Float) Float

export extern fn acos(value Float) Float

export extern fn asin(value Float) Float

export extern fn atan(value Float) Float

export extern fn atan2(y, x Float) Float

export extern fn cos(value Float) Float

export extern fn cosh(value Float) Float

export extern fn exp(value Float) Float

export extern fn hypot(left, right Float) Float

export extern fn log(value Float) Float

export extern fn log10(value Float) Float

export extern fn log2(value Float) Float

export extern fn pow(base, exponent Float) Float

export extern fn fmod(left, right Float) Float

export extern fn sin(value Float) Float

export extern fn sinh(value Float) Float

export extern fn tan(value Float) Float

export extern fn tanh(value Float) Float

export extern fn acosh(value Float) Float

export extern fn asinh(value Float) Float

export extern fn atanh(value Float) Float

export extern fn cbrt(value Float) Float

export extern fn expm1(value Float) Float

export extern fn log1p(value Float) Float
