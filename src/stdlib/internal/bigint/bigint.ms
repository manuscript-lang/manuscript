// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, list_ptr from "@std/c.ms",
	panic from "@std/core.ms",
	BigInt from "@std/math/math.ms",

	count_of from "@std/internal/c/int.ms",
	ldexp, log2 from "@std/internal/c/libm.ms",
	invalid_data, invalid_input, limit_exceeded from "@std/internal/runtime/errors.ms",
	Bignum,
	BnCtx,
	msrt_post_fault,
	msstd_big_bn,
	msstd_big_wrap,
	msstd_bn_ctx,
	msstd_bn_is_no_inverse,
	msstd_bn_must from "@std/internal/runtime/math.ms",
)

extern fn BN_new() Ptr[Bignum]?

extern fn BN_free(a Ptr[Bignum]?) Void

extern fn BN_dup(a ConstPtr[Bignum]?) Ptr[Bignum]?

extern fn BN_add(r Ptr[Bignum], a, b ConstPtr[Bignum]) CInt

extern fn BN_sub(r Ptr[Bignum], a, b ConstPtr[Bignum]) CInt

extern fn BN_mul(r Ptr[Bignum], a, b ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

extern fn BN_div(dv, rem Ptr[Bignum]?, m, d ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

extern fn BN_nnmod(r Ptr[Bignum], m, d ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

extern fn BN_cmp(a, b ConstPtr[Bignum]) CInt

extern fn BN_mod_exp(r Ptr[Bignum], a, p, m ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

extern fn BN_mod_inverse(
	ret Ptr[Bignum]?, a, n ConstPtr[Bignum], ctx Ptr[BnCtx]
) Ptr[Bignum]?

extern fn BN_lshift(r Ptr[Bignum], a ConstPtr[Bignum], n CInt) CInt

extern fn BN_rshift(r Ptr[Bignum], a ConstPtr[Bignum], n CInt) CInt

extern fn BN_set_negative(b Ptr[Bignum], n CInt) Void

extern fn BN_is_negative(b ConstPtr[Bignum]) CInt

extern fn BN_is_zero(a ConstPtr[Bignum]) CInt

extern fn BN_is_one(a ConstPtr[Bignum]) CInt

extern fn BN_num_bits(a ConstPtr[Bignum]) CInt

extern fn BN_clear_bit(a Ptr[Bignum], n CInt) CInt

extern fn BN_lebin2bn(s ConstPtr[UInt8], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

extern fn BN_bn2lebinpad(a ConstPtr[Bignum], to Ptr[UInt8], tolen CInt) CInt

extern fn memset(dst Ptr[UInt8], c CInt, n CSize) Ptr[UInt8]?

MAX_BITS := 16777216
export I64_MAX UInt := 9223372036854775807
export DIGITS := "0123456789abcdefghijklmnopqrstuvwxyz"

export fn einval[T]() T! {
	return error(invalid_input())
}

export fn eoverflow[T]() T! {
	return error(limit_exceeded())
}

export fn ebadmsg[T]() T! {
	return error(invalid_data())
}

fn bn_ok(ok Bool) Void {
	c0 CInt := 0
	c1 CInt := 1
	msstd_bn_must(if ok { c1 } else { c0 })
}

fn bn_new() Ptr[Bignum] {
	p := BN_new()
	if p != null { return p }

	msstd_bn_must(0)
	panic("bignum: out of memory")
}

fn bn_dup_ptr(p ConstPtr[Bignum]) Ptr[Bignum] {
	r := BN_dup(p)
	if r != null { return r }

	msstd_bn_must(0)
	panic("bignum: out of memory")
}

fn bn_dup_val(hold a &BigInt) Ptr[Bignum] {
	p := msstd_big_bn(a)
	if p != null { return bn_dup_ptr(p) }

	return bn_new()
}

fn big_clone(a &BigInt) BigInt {
	p := msstd_big_bn(a)
	if p == null { return msstd_big_wrap(null) }

	return msstd_big_wrap(bn_dup_ptr(p))
}

export fn msstd_big_sign(hold a &BigInt) Int {
	p := msstd_big_bn(a)
	if p == null { return 0 }

	return if BN_is_negative(p).to_int() != 0 { -1 } else { 1 }
}

export fn msstd_big_bits(hold a &BigInt) Int {
	p := msstd_big_bn(a)
	if p != null { return BN_num_bits(p).to_int() }

	return 0
}

export fn msstd_big_abs(a &BigInt) BigInt {
	p := msstd_big_bn(a)
	if p != null and BN_is_negative(p).to_int() != 0 { return msstd_bigint_negate(a) }

	return big_clone(a)
}

fn msstd_big_is_pow2(hold a &BigInt) UInt8 {
	p := msstd_big_bn(a)
	if p == null { return 0 }

	b := BN_num_bits(p).to_int()
	if b < 2 { return 0 }

	t := bn_dup_ptr(p)
	msstd_bn_must(BN_clear_bit(t, (b - 1).to_int32() or 0))

	yes := BN_is_zero(t.as_const()).to_int() != 0
	BN_free(t)
	return if yes { 1 } else { 0 }
}

fn msstd_big_lshift(a &BigInt, count Int) BigInt {
	p := msstd_big_bn(a)
	if p == null { return msstd_big_wrap(null) }

	r := bn_new()
	msstd_bn_must(BN_lshift(r, p, count.to_int32() or 0))
	return msstd_big_wrap(r)
}

fn msstd_big_rshift_mag(a &BigInt, count Int) BigInt {
	p := msstd_big_bn(a)
	if p == null or count >= BN_num_bits(p).to_int() { return msstd_big_wrap(null) }

	r := bn_new()
	msstd_bn_must(BN_rshift(r, p, count.to_int32() or 0))
	BN_set_negative(r, 0)
	return msstd_big_wrap(r)
}

export fn msstd_big_to_le(hold a &BigInt, var dst &List[UInt8], len UInt) Int {
	if len == 0 { return 0 }

	p := msstd_big_bn(a)

	if p != null {
		res := BN_bn2lebinpad(p, list_ptr(dst), (len.to_int() or 0).to_int32() or 0).to_int()
		bn_ok(res >= 0)
		return (BN_num_bits(p).to_int() + 7) / 8
	}

	void memset(list_ptr(dst), 0, len)
	return 0
}

export fn msstd_big_from_le(neg UInt8, src &Bytes, len UInt) BigInt {
	if len == 0 { return msstd_big_wrap(null) }

	bn := BN_lebin2bn(bytes_ptr(src), (len.to_int() or 0).to_int32() or 0, null)
	bn_ok(bn != null)
	if bn == null { return msstd_big_wrap(null) }

	if BN_is_zero(bn.as_const()).to_int() != 0 {
		BN_free(bn)
		return msstd_big_wrap(null)
	}

	if neg != 0 { BN_set_negative(bn, 1) }
	return msstd_big_wrap(bn)
}

export fn msstd_bigint_from_int(value Int) BigInt {
	if value == 0 { return msstd_big_wrap(null) }

	w0 UInt64 := 0
	w1 UInt64 := 1
	mag := if value < 0 {
		((-(value + 1)).to_uint64() or w0) + w1
	} else {
		value.to_uint64() or w0
	}
	var bb = BytesBuilder()
	bb.append_uint64_le(mag)

	raw := bb.build()
	return msstd_big_from_le(if value < 0 { 1 } else { 0 }, raw, 8)
}

export fn msstd_bigint_add(a, b &BigInt) BigInt {
	ca := msstd_big_bn(a)
	if ca == null { return big_clone(b) }

	cb := msstd_big_bn(b)
	if cb == null { return big_clone(a) }

	r := bn_new()
	msstd_bn_must(BN_add(r, ca, cb))
	return msstd_big_wrap(r)
}

export fn msstd_bigint_subtract(a, b &BigInt) BigInt {
	cb := msstd_big_bn(b)
	if cb == null { return big_clone(a) }

	ca := msstd_big_bn(a)
	if ca == null { return msstd_bigint_negate(b) }

	r := bn_new()
	msstd_bn_must(BN_sub(r, ca, cb))
	return msstd_big_wrap(r)
}

export fn msstd_bigint_multiply(a, b &BigInt) BigInt {
	ca := msstd_big_bn(a)
	if ca == null { return msstd_big_wrap(null) }

	cb := msstd_big_bn(b)
	if cb == null { return msstd_big_wrap(null) }

	r := bn_new()
	msstd_bn_must(BN_mul(r, ca, cb, msstd_bn_ctx()))
	return msstd_big_wrap(r)
}

export fn msstd_bigint_quotient(a, b &BigInt) BigInt {
	cb := msstd_big_bn(b)

	if cb == null {
		msrt_post_fault(4, "BigInt./: division by zero; right must be nonzero, found 0")
		return msstd_big_wrap(null)
	}

	ca := msstd_big_bn(a)
	if ca == null { return msstd_big_wrap(null) }

	q := bn_new()
	msstd_bn_must(BN_div(q, null, ca, cb, msstd_bn_ctx()))
	return msstd_big_wrap(q)
}

export fn msstd_bigint_modulo(a, b &BigInt) BigInt {
	cb := msstd_big_bn(b)

	if cb == null {
		msrt_post_fault(4, "BigInt.%: division by zero; right must be nonzero, found 0")
		return msstd_big_wrap(null)
	}

	ca := msstd_big_bn(a)
	if ca == null { return msstd_big_wrap(null) }

	rem := bn_new()
	msstd_bn_must(BN_div(null, rem, ca, cb, msstd_bn_ctx()))
	return msstd_big_wrap(rem)
}

export fn msstd_bigint_compare(hold a, b &BigInt) Int {
	ca := msstd_big_bn(a)
	cb := msstd_big_bn(b)

	if ca == null {
		if cb == null { return 0 }
		return if BN_is_negative(cb).to_int() != 0 { 1 } else { -1 }
	}

	if cb == null { return if BN_is_negative(ca).to_int() != 0 { -1 } else { 1 } }

	return BN_cmp(ca, cb).to_int()
}

export fn msstd_bigint_negate(a &BigInt) BigInt {
	ca := msstd_big_bn(a)
	if ca == null { return msstd_big_wrap(null) }

	r := bn_dup_ptr(ca)
	BN_set_negative(r, if BN_is_negative(ca).to_int() != 0 { 0 } else { 1 })
	return msstd_big_wrap(r)
}

export fn msstd_bigint_gcd(a, b &BigInt) BigInt {
	if msstd_big_bn(a) == null and msstd_big_bn(b) == null {
		return msstd_big_wrap(null)
	}

	ctx := msstd_bn_ctx()
	var l = bn_dup_val(a)
	var s = bn_dup_val(b)
	var r = bn_new()
	BN_set_negative(l, 0)
	BN_set_negative(s, 0)

	while BN_is_zero(s.as_const()).to_int() == 0 {
		msstd_bn_must(BN_div(null, r, l.as_const(), s.as_const(), ctx))

		tmp := l
		l = s
		s = r
		r = tmp
	}

	BN_free(s)
	BN_free(r)
	return msstd_big_wrap(l)
}

export fn msstd_bigint_pow_mod(a, exp, mod &BigInt) BigInt! {
	ce := msstd_big_bn(exp)
	if ce != null and BN_is_negative(ce).to_int() != 0 { return einval() }

	cm := msstd_big_bn(mod)
	if cm == null or BN_is_negative(cm).to_int() != 0 { return einval() }

	ctx := msstd_bn_ctx()
	base := bn_new()
	res := bn_new()
	av := bn_dup_val(a)
	ev := bn_dup_val(exp)
	bn_ok(
		BN_nnmod(base, av.as_const(), cm, ctx).to_int() != 0 and BN_mod_exp(
			res, base.as_const(), ev.as_const(), cm, ctx
		).to_int() != 0
	)
	BN_free(av)
	BN_free(ev)
	BN_free(base)
	return ok(msstd_big_wrap(res))
}

export fn msstd_bigint_inverse_mod(a, mod &BigInt) BigInt? {
	cm := msstd_big_bn(mod)
	if cm == null or BN_is_negative(cm).to_int() != 0 { return null }
	if BN_is_one(cm).to_int() != 0 { return msstd_big_wrap(null) }

	ctx := msstd_bn_ctx()
	base := bn_new()
	av := bn_dup_val(a)
	msstd_bn_must(BN_nnmod(base, av.as_const(), cm, ctx))
	BN_free(av)

	res := BN_mod_inverse(null, base.as_const(), cm, ctx)
	BN_free(base)

	if res == null {
		void msstd_bn_is_no_inverse()
		return null
	}

	return msstd_big_wrap(res)
}

export fn msstd_bigint_sign(hold a &BigInt) Int {
	return msstd_big_sign(a)
}

export fn msstd_bigint_abs(hold a &BigInt) BigInt {
	return msstd_big_abs(a)
}

export fn msstd_bigint_bit_not(hold a &BigInt) BigInt {
	return -a - msstd_bigint_from_int(1)
}

export fn msstd_bigint_divide(hold a, b &BigInt) BigInt! {
	if msstd_big_sign(b) == 0 { return einval() }
	return ok(a / b)
}

export fn msstd_bigint_remainder(hold a, b &BigInt) BigInt! {
	if msstd_big_sign(b) == 0 { return einval() }
	return ok(a % b)
}

export fn msstd_bigint_lcm(hold a, b &BigInt) BigInt {
	if msstd_big_sign(a) == 0 or msstd_big_sign(b) == 0 {
		return msstd_bigint_from_int(0)
	}
	return msstd_big_abs((a / a.gcd(b)) * b)
}

export fn msstd_bigint_sqrt(hold a &BigInt) BigInt! {
	s := msstd_big_sign(a)
	if s < 0 { return einval() }
	if s == 0 { return ok(msstd_bigint_from_int(0)) }

	var x = msstd_big_lshift(msstd_bigint_from_int(1), (msstd_big_bits(a) + 1) / 2)
	var y = msstd_big_rshift_mag(x + a / x, 1)

	while y.compare(x) < 0 {
		x = y
		y = msstd_big_rshift_mag(x + a / x, 1)
	}

	return ok(x)
}

fn u64_word_from_le(buf &List[UInt8], nbytes UInt) UInt64 {
	var word UInt64 = 0
	for k in 0..nbytes {
		word = (word << 8) | buf[nbytes - 1 - k].to_uint64()
	}
	return word
}

export fn msstd_bigint_to_int(hold a &BigInt) Int? {
	s := msstd_big_sign(a)
	if s == 0 { return 0 }

	bits := msstd_big_bits(a)
	if bits > 64 { return null }

	zero UInt8 := 0
	var buf = [zero].repeated(8)
	void msstd_big_to_le(a, buf, 8)

	mag := u64_word_from_le(buf, 8)
	w1 UInt64 := 1
	hi_bit := w1 << 63

	if s < 0 {
		if mag > hi_bit { return null }
		if mag == hi_bit { return -9223372036854775807 - 1 }

		return -(mag.to_int() or 0)
	}

	if mag >= hi_bit { return null }

	return mag.to_int()
}

// Whether any of the lowest `count` bits of the little-endian bytes `raw` is set.
fn low_bits_set(raw &List[UInt8], count Int) Bool {
	full := count_of(count / 8)
	for k in 0..full {
		if raw[k] != 0 { return true }
	}

	rem := count % 8
	return rem > 0 and (raw[full].to_int() & ((1 << rem) - 1)) != 0
}

// The 64 bits of `a` from bit `shift` up, as an unsigned word.
fn word_at(hold a &BigInt, shift Int) UInt64 {
	zero UInt8 := 0
	var buf = [zero].repeated(8)
	void msstd_big_to_le(msstd_big_rshift_mag(a, shift), buf, 8)
	return u64_word_from_le(buf, 8)
}

export fn msstd_bigint_to_float(hold a &BigInt) Float {
	s := msstd_big_sign(a)
	if s == 0 { return 0.0 }

	bits := msstd_big_bits(a)

	if bits <= 64 {
		mag := word_at(a, 0).to_float()
		return if s < 0 { -mag } else { mag }
	}

	// Keep the top 64 bits; the bits below only break ties, so one sticky bit stands
	// in.
	shift := bits - 64
	var word = word_at(a, shift)
	zero UInt8 := 0
	nbytes := count_of((bits + 7) / 8)
	var raw = [zero].repeated(nbytes)
	void msstd_big_to_le(a, raw, nbytes)

	if low_bits_set(raw, shift) {
		w1 UInt64 := 1
		word = word | w1
	}

	mag := ldexp(word.to_float(), shift.to_int32() or 0)
	return if s < 0 { -mag } else { mag }
}

fn exceeds_log2_limit(hold a &BigInt, bits, exponent Int) Bool {
	if bits <= 1 { return false }
	if bits - 1 >= (MAX_BITS + exponent - 1) / exponent { return true }

	shift := if bits > 64 { bits - 64 } else { 0 }
	top_f := word_at(a, shift).to_float()
	if top_f <= 0.0 { return false }

	return (
		exponent.to_float() * (log2(top_f) + shift.to_float()) > (
			MAX_BITS.to_float() + 1.001
		)
	)
}

export fn msstd_bigint_pow(hold a &BigInt, exponent Int) BigInt! {
	if exponent < 0 { return einval() }
	if exponent == 0 { return ok(msstd_bigint_from_int(1)) }

	bits := msstd_big_bits(a)
	if exponent == 1 or bits <= 1 { return pow_degenerate(a, bits, exponent) }
	if msstd_big_is_pow2(a) != 0 { return pow_of_two(a, bits, exponent) }
	if exceeds_log2_limit(a, bits, exponent) { return eoverflow() }

	res := pow_by_squaring(a, exponent)
	if msstd_big_bits(res) > MAX_BITS { return eoverflow() }

	return ok(res)
}

// `a` to the `exponent` by repeated squaring.
fn pow_by_squaring(a &BigInt, exponent Int) BigInt {
	var base = a.clone()
	var res = msstd_bigint_from_int(1)
	var exp = exponent

	while exp > 0 {
		if (exp & 1) != 0 { res *= base }
		exp = exp >>> 1
		if exp > 0 { base *= base }
	}

	return res
}

// `a` to the `exponent` when `a` is 0, 1 or -1 or the exponent is 1.
fn pow_degenerate(hold a &BigInt, bits, exponent Int) BigInt! {
	if exponent == 1 {
		if bits > MAX_BITS { return eoverflow() }
		return ok(a.clone())
	}

	if bits == 0 { return ok(msstd_bigint_from_int(0)) }

	odd := (exponent & 1) != 0
	return ok(msstd_bigint_from_int(if msstd_big_sign(a) < 0 and odd { -1 } else { 1 }))
}

// `a` to the `exponent` when `a` is a power of two: a shift.
fn pow_of_two(hold a &BigInt, bits, exponent Int) BigInt! {
	k := bits - 1
	if exponent > (MAX_BITS - 1) / k { return eoverflow() }

	mag := msstd_big_lshift(msstd_bigint_from_int(1), k * exponent)
	return ok(if msstd_big_sign(a) < 0 and (exponent & 1) != 0 { -mag } else { mag })
}

export fn msstd_bigint_shift_left(hold a &BigInt, count Int) BigInt! {
	if count < 0 { return einval() }
	if msstd_big_sign(a) == 0 { return ok(msstd_bigint_from_int(0)) }

	bits := msstd_big_bits(a)
	if count > MAX_BITS or bits + count > MAX_BITS { return eoverflow() }

	return ok(msstd_big_lshift(a, count))
}

export fn msstd_bigint_shift_right(hold a &BigInt, count Int) BigInt! {
	if count < 0 { return einval() }

	s := msstd_big_sign(a)
	if s == 0 { return ok(msstd_bigint_from_int(0)) }

	bits := msstd_big_bits(a)
	if count >= bits {
		return ok(msstd_bigint_from_int(if s < 0 { -1 } else { 0 }))
	}

	mag := msstd_big_rshift_mag(a, count)
	if s > 0 { return ok(mag) }

	zero UInt8 := 0
	nbytes := count_of((bits + 7) / 8)
	var raw = [zero].repeated(nbytes)
	void msstd_big_to_le(a, raw, nbytes)
	if low_bits_set(raw, count) { return ok(-mag - msstd_bigint_from_int(1)) }

	return ok(-mag)
}

fn to_twos_le(hold a &BigInt, len UInt) List[UInt8] {
	zero UInt8 := 0
	var out = [zero].repeated(len)
	if msstd_big_sign(a) == 0 { return out }

	void msstd_big_to_le(a, out, len)
	if msstd_big_sign(a) > 0 { return out }

	negate_twos(out)
	return out
}

// Negates little-endian two's-complement bytes in place: inverts them and adds one.
fn negate_twos(var out &List[UInt8]) Void {
	var carry = 1

	for i in 0..out.length() {
		sum := ((~out[i].to_int()) & 255) + carry
		out[i] = (sum & 255).to_uint8() or 0
		carry = sum >>> 8
	}
}

fn bitwise_op(hold a, b &BigInt, op Int) BigInt {
	ba := msstd_big_bits(a)
	bb := msstd_big_bits(b)
	mb := ba.max(bb)
	len := count_of(mb / 8 + 1)
	la := to_twos_le(a, len)
	lb := to_twos_le(b, len)
	zero UInt8 := 0
	var out = [zero].repeated(len)

	for i in 0..len {
		va := la[i].to_int()
		vb := lb[i].to_int()
		res := if op == 0 { va & vb } else if op == 1 { va | vb } else { va ^ vb }
		out[i] = res.to_uint8() or zero
	}

	neg := (out[len - 1].to_int() & 128) != 0
	if neg { negate_twos(out) }

	bbytes := Bytes(out)
	return msstd_big_from_le(if neg { 1 } else { 0 }, bbytes, len)
}

export fn msstd_bigint_bit_and(hold a, b &BigInt) BigInt {
	return bitwise_op(a, b, 0)
}

export fn msstd_bigint_bit_or(hold a, b &BigInt) BigInt {
	return bitwise_op(a, b, 1)
}

export fn msstd_bigint_bit_xor(hold a, b &BigInt) BigInt {
	return bitwise_op(a, b, 2)
}
