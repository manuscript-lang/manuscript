import (
	stdout from "@std/io/io.ms",
	monotonic from "@std/time.ms",
)

fn say(text &String) Void {
	void stdout().write(text.clone())
}

fn k_fma(a, b &List[Float32], var out &List[Float32], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] * b[i] + 1.5
	}
}

fn k_scale64(a &List[Float], var out &List[Float], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] * 2.0
	}
}

fn k_intadd(a, b &List[Int], var out &List[Int], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] + b[i]
	}
}

fn k_stencil(a &List[Float32], var out &List[Float32], n UInt) Void {
	for i in 0..n - 1 {
		out[i] = a[i] + a[i + 1]
	}
}

fn k_base(w, x &List[Float32], var out &List[Float32], base, n UInt) Void {
	for i in 0..n {
		out[i] = w[base + i] * x[i]
	}
}

fn k_clamp(a &List[Float32], var out &List[Float32], n UInt) Void {
	for i in 0..n {
		v := a[i]
		out[i] = if v < 0.0 { 0.0 } else { (if v > 1.0 { 1.0 } else { v }) }
	}
}

fn k_conv(a &List[Int], var out &List[Float], n UInt) Void {
	for i in 0..n {
		out[i] = a[i].to_float() * 0.5
	}
}

fn k_dot(a, b &List[Float32], n UInt) Float32 {
	var acc Float32 = 0.0
	for i in 0..n {
		acc += a[i] * b[i]
	}
	return acc
}

fn k_wrap32(code &List[UInt32], n UInt) Int {
	var acc = 0
	for round in 0..4 {
		for i in 0..n {
			acc = (acc + code[i].to_int() * 31 + round) & 0xFFFF_FFFF
		}
	}
	return acc
}

fn report(name &String, flops, reps UInt, t Int) Void {
	say(f"{name} {(flops * reps).to_float() / t.to_float()}\n")
}

fn main() Void {
	n UInt := 4096
	var f1 = List[Float32]()
	var f2 = List[Float32]()
	var fo = List[Float32]()
	var d1 = List[Float]()
	var d2 = List[Float]()
	var i1 = List[Int]()
	var i2 = List[Int]()
	var io = List[Int]()
	var u1 = List[UInt32]()

	for k in 0..n + 8 {
		f1.append((k % 7).to_float32() * 0.25 - 0.5)
		f2.append((k % 5).to_float32() * 0.5)
		fo.append(0.0)
		d1.append((k % 7).to_float() * 0.25)
		d2.append(0.0)
		i1.append((k % 11).to_int() or 0)
		i2.append((k % 13).to_int() or 0)
		io.append(0)
		u1.append(((k * 2654435761) & 0xFFFF_FFFF).to_uint32() or 0)
	}

	reps UInt := 100000
	var t = monotonic()
	for _r in 0..reps {
		k_fma(f1, f2, fo, n)
	}
	report("fma32", 2 * n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()
	for _r in 0..reps {
		k_scale64(d1, d2, n)
	}
	report("scale64", n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()
	for _r in 0..reps {
		k_intadd(i1, i2, io, n)
	}
	report("intadd", n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()
	for _r in 0..reps {
		k_stencil(f1, fo, n)
	}
	report("stencil", n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()
	for _r in 0..reps {
		k_base(f1, f2, fo, 8, n)
	}
	report("base", n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()
	for _r in 0..reps {
		k_clamp(f1, fo, n)
	}
	report("clamp", n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()
	for _r in 0..reps {
		k_conv(i1, d2, n)
	}
	report("conv", n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()

	var s Float32 = 0.0
	for _r in 0..reps {
		s += k_dot(f1, f2, n)
	}
	report("dot32", 2 * n, reps, monotonic().difference(t).to_nanoseconds())
	t = monotonic()

	var w = 0
	for r in 0..reps {
		w += k_wrap32(u1, n) + ((r % 3).to_int() or 0)
	}
	report("wrap32", 16 * n, reps, monotonic().difference(t).to_nanoseconds())
	say(f"check {fo[5]} {d2[5]} {io[5]} {s} {w}\n")
}
