import (
	stdout from "@std/io/io.ms",
	monotonic from "@std/time.ms",
)

fn say(text &String) Void {
	void stdout().write(text.clone())
}

fn k_add32(a, b &List[Int32], var out &List[Int32], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] + b[i]
	}
}

fn k_mad16(a, b &List[Int16], var out &List[Int16], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] - b[i]
	}
}

fn k_add8(a, b &List[UInt8], var out &List[UInt8], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] + b[i]
	}
}

fn k_fma(a, b &List[Float32], var out &List[Float32], n UInt) Void {
	for i in 0..n {
		out[i] = a[i] * b[i] + 1.5
	}
}

fn report(name &String, flops, reps UInt, t Int) Void {
	say(f"{name} {(flops * reps).to_float() / t.to_float()}\n")
}

fn main() Void {
	n UInt := 4096
	var a32 = List[Int32]()
	var b32 = List[Int32]()
	var o32 = List[Int32]()
	var a16 = List[Int16]()
	var b16 = List[Int16]()
	var o16 = List[Int16]()
	var a8 = List[UInt8]()
	var b8 = List[UInt8]()
	var o8 = List[UInt8]()
	var f1 = List[Float32]()
	var f2 = List[Float32]()
	var fo = List[Float32]()

	for k0 in 0..n + 8 {
		k := k0.to_int() or 0
		a32.append((k % 7).to_int32() or 0)
		b32.append((k % 5).to_int32() or 0)
		o32.append(0)
		a16.append((k % 7).to_int16() or 0)
		b16.append((k % 5).to_int16() or 0)
		o16.append(0)
		a8.append((k % 7).to_uint8() or 0)
		b8.append((k % 5).to_uint8() or 0)
		o8.append(0)
		f1.append((k % 7).to_float32() * 0.25 - 0.5)
		f2.append((k % 5).to_float32() * 0.5)
		fo.append(0.0)
	}

	reps UInt := 100000
	var t = monotonic()
	for _r in 0..reps {
		k_add32(a32, b32, o32, n)
	}
	report("add32", n, reps, monotonic().difference(t).nanos)
	t = monotonic()
	for _r in 0..reps {
		k_mad16(a16, b16, o16, n)
	}
	report("sub16", n, reps, monotonic().difference(t).nanos)
	t = monotonic()
	for _r in 0..reps {
		k_add8(a8, b8, o8, n)
	}
	report("add8", n, reps, monotonic().difference(t).nanos)
	t = monotonic()
	for _r in 0..reps {
		k_fma(f1, f2, fo, n)
	}
	report("fma32", 2 * n, reps, monotonic().difference(t).nanos)
	say(f"check {o32[5]} {o16[5]} {o8[5]} {fo[5]}\n")
}
