// conform: tags=ownership,tier-stdlib
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	Closeable, panic from "@std/core.ms",
	* as json from "@std/data/json.ms",
	Pipe, WriteStream, pipe from "@std/io/io.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
	milliseconds, sleep from "@std/time.ms",
)

// --- 1. Closure capturing > 16 moved Closeable resources and var Strings ---
type CountRes {
	id Int
	open Bool
	out WriteStream[Int]
}

fn move CountRes.close() Void! {
	if self.open {
		self.open = false
		void self.out.write(self.id)
	}
}

fn escape_unit(move f fn() Int) fn() Int {
	return f
}

fn run_18_moved_captures(closed &Pipe[Int]) Int! {
	r0 := CountRes(id: 0, open: true, out: closed.writer())
	r1 := CountRes(id: 1, open: true, out: closed.writer())
	r2 := CountRes(id: 2, open: true, out: closed.writer())
	r3 := CountRes(id: 3, open: true, out: closed.writer())
	r4 := CountRes(id: 4, open: true, out: closed.writer())
	r5 := CountRes(id: 5, open: true, out: closed.writer())
	r6 := CountRes(id: 6, open: true, out: closed.writer())
	r7 := CountRes(id: 7, open: true, out: closed.writer())
	r8 := CountRes(id: 8, open: true, out: closed.writer())
	r9 := CountRes(id: 9, open: true, out: closed.writer())
	r10 := CountRes(id: 10, open: true, out: closed.writer())
	r11 := CountRes(id: 11, open: true, out: closed.writer())
	r12 := CountRes(id: 12, open: true, out: closed.writer())
	r13 := CountRes(id: 13, open: true, out: closed.writer())
	r14 := CountRes(id: 14, open: true, out: closed.writer())
	r15 := CountRes(id: 15, open: true, out: closed.writer())
	r16 := CountRes(id: 16, open: true, out: closed.writer())
	r17 := CountRes(id: 17, open: true, out: closed.writer())
	var s0 = "s0-heap-".repeat(6)
	var s1 = "s1-heap-".repeat(6)
	var s2 = "s2-heap-".repeat(6)
	var s3 = "s3-heap-".repeat(6)
	var s4 = "s4-heap-".repeat(6)
	var s5 = "s5-heap-".repeat(6)
	var s6 = "s6-heap-".repeat(6)
	var s7 = "s7-heap-".repeat(6)
	var s8 = "s8-heap-".repeat(6)
	var s9 = "s9-heap-".repeat(6)
	var s10 = "s10-heap-".repeat(6)
	var s11 = "s11-heap-".repeat(6)
	var s12 = "s12-heap-".repeat(6)
	var s13 = "s13-heap-".repeat(6)
	var s14 = "s14-heap-".repeat(6)
	var s15 = "s15-heap-".repeat(6)
	var s16 = "s16-heap-".repeat(6)
	var s17 = "s17-heap-".repeat(6)
	f := escape_unit(
		() => (
			r0.id + r1.id + r2.id + r3.id + r4.id + r5.id + r6.id + r7.id + r8.id
			+ r9.id + r10.id + r11.id + r12.id + r13.id + r14.id + r15.id + r16.id
			+ r17.id + (s0.length().to_int() or 0) + (s1.length().to_int() or 0)
			+ (s2.length().to_int() or 0) + (s3.length().to_int() or 0)
			+ (s4.length().to_int() or 0) + (s5.length().to_int() or 0)
			+ (s6.length().to_int() or 0) + (s7.length().to_int() or 0)
			+ (s8.length().to_int() or 0) + (s9.length().to_int() or 0)
			+ (s10.length().to_int() or 0) + (s11.length().to_int() or 0)
			+ (s12.length().to_int() or 0) + (s13.length().to_int() or 0)
			+ (s14.length().to_int() or 0) + (s15.length().to_int() or 0)
			+ (s16.length().to_int() or 0) + (s17.length().to_int() or 0)
		)
	)
	panic("unwind-after-18-captures")
	return ok(f())
}

fn drain_count(p &Pipe[Int]) Int! {
	var count = 0

	while true {
		item := p.receive()?
		if item == null {
			break
		}

		count += 1
	}

	return ok(count)
}

test "closure capturing more than 16 moved resources and vars does not double-close or double-free on unwind" {
	closed := pipe[Int](64)
	r := promise(() => run_18_moved_captures(closed)).wait()
	_ := expect_error(r)?
	expect_equal(expect_ok(drain_count(closed))?, 18)?
}

// --- 2. Closure with defaulted borrowed drop param and no other slotted locals ---
fn make_default_str() String {
	return "default-heap-string-payload-".repeat(4)
}

fn boom_int() Int {
	panic("boom-default-closure")
}

fn run_default_closure_body() Int! {
	f := fn(s &String = make_default_str()) Int {
		_ := boom_int()
		return s.length().to_int() or 0
	}

	return ok(f())
}

fn run_default_closure_arg() Int! {
	f := fn(s &String = make_default_str(), n Int = boom_int()) Int {
		return (s.length().to_int() or 0) + n
	}
	return ok(f())
}

test "closure defaulted borrowed String param drops on unwind without other slotted locals" {
	r1 := promise(() => run_default_closure_body()).wait()
	_ := expect_error(r1)?

	r2 := promise(() => run_default_closure_arg()).wait()
	_ := expect_error(r2)?
}

// --- 3. hl_release_moved_param shields Closeable closer during unwind ---
type ParkingRes {
	open Bool
	out WriteStream[Int]
}

fn move ParkingRes.close() Void! {
	if self.open {
		self.open = false
		void sleep(milliseconds(1)).wait()
		void self.out.write(1)
	}
}

fn borrow_res_and_boom(r &ParkingRes) Int {
	if r.open {
		panic("boom-adapt-res")
	}
	return 0
}

fn call_via_fn(f fn(ParkingRes) Int, done &Pipe[Int]) Int {
	return f(ParkingRes(open: true, out: done.writer()))
}

test "hl_release_moved_param shields Closeable closer that parks on unwind" {
	done := pipe[Int](8)
	r := promise(() => ok(call_via_fn(borrow_res_and_boom, done))).wait()
	_ := expect_error(r)?
	expect_equal(expect_ok(drain_count(done))?, 1)?
}

// --- 4. Optional struct with >= 64 byte-aligned leaves (offsets[1] == 1) ---
type Small64 {
	f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, f17, f18, f19, f20, f21, f22, f23, f24, f25, f26, f27, f28, f29, f30, f31 UInt8
	f32, f33, f34, f35, f36, f37, f38, f39, f40, f41, f42, f43, f44, f45, f46, f47, f48, f49, f50, f51, f52, f53, f54, f55, f56, f57, f58, f59, f60, f61, f62, f63 UInt8
}

test "optional struct with 64 UInt8 leaves formats and JSON round-trips without OOB offset corruption" {
	v := Small64(
		f0: 1, f1: 2, f2: 3, f3: 4, f4: 5, f5: 6, f6: 7, f7: 8, f8: 9, f9: 10, f10: 11,
		f11: 12, f12: 13, f13: 14, f14: 15, f15: 16, f16: 17, f17: 18, f18: 19, f19: 20,
		f20: 21, f21: 22, f22: 23, f23: 24, f24: 25, f25: 26, f26: 27, f27: 28, f28: 29,
		f29: 30, f30: 31, f31: 32, f32: 33, f33: 34, f34: 35, f35: 36, f36: 37, f37: 38,
		f38: 39, f39: 40, f40: 41, f41: 42, f42: 43, f43: 44, f44: 45, f45: 46, f46: 47,
		f47: 48, f48: 49, f49: 50, f50: 51, f51: 52, f52: 53, f53: 54, f54: 55, f55: 56,
		f56: 57, f57: 58, f58: 59, f59: 60, f60: 61, f61: 62, f62: 63, f63: 64
	)
	opt Small64? := v
	txt := f"{opt}"
	expect_equal(
		txt.contains("f0: 1,") and txt.contains("f63: 64,") and txt.contains(
			"f9: 10)"
		),
		true,
	)?

	encoded := expect_ok(json.stringify(opt))?
	decoded := expect_ok(json.parse[Small64?](encoded))?
	expect_equal(decoded != null, true)?

	if decoded != null {
		expect_equal(decoded.f0, 1)?
		expect_equal(decoded.f1, 2)?
		expect_equal(decoded.f62, 63)?
		expect_equal(decoded.f63, 64)?
	}
}

// --- 5. High-arity interface methods (18 and 32 explicit params) and adapted fn (18 owned params) ---
interface WideOps {
	hold fn pick18(
		a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16,
		a17 Int
	) &String
	fn sum32(
		a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17,
		a18, a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29, a30, a31 Int
	) Int
}

type WideImpl {
	label String
}

fn hold WideImpl.pick18(
	a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17 Int
) &String {
	_ := (
		a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + a12 + a13 + a14
		+ a15 + a16 + a17
	)
	return self.label
}

fn WideImpl.sum32(
	a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17, a18,
	a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29, a30, a31 Int
) Int {
	return (
		a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + a12 + a13 + a14
		+ a15 + a16 + a17 + a18 + a19 + a20 + a21 + a22 + a23 + a24 + a25 + a26 + a27
		+ a28 + a29 + a30 + a31
	)
}

fn borrow18(
	s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11, s12, s13, s14, s15, s16,
	s17 &String
) Int {
	return (
		(s0.length().to_int() or 0) + (s1.length().to_int() or 0)
		+ (s2.length().to_int() or 0) + (s3.length().to_int() or 0)
		+ (s4.length().to_int() or 0) + (s5.length().to_int() or 0)
		+ (s6.length().to_int() or 0) + (s7.length().to_int() or 0)
		+ (s8.length().to_int() or 0) + (s9.length().to_int() or 0)
		+ (s10.length().to_int() or 0) + (s11.length().to_int() or 0)
		+ (s12.length().to_int() or 0) + (s13.length().to_int() or 0)
		+ (s14.length().to_int() or 0) + (s15.length().to_int() or 0)
		+ (s16.length().to_int() or 0) + (s17.length().to_int() or 0)
	)
}

fn invoke_owned18(
	f fn(
		String, String, String, String, String, String, String, String, String, String,
		String, String, String, String, String, String, String, String
	) Int
) Int {
	return f(
		"a0-".repeat(8), "a1-".repeat(8), "a2-".repeat(8), "a3-".repeat(8),
		"a4-".repeat(8), "a5-".repeat(8), "a6-".repeat(8), "a7-".repeat(8),
		"a8-".repeat(8), "a9-".repeat(8), "a10".repeat(8), "a11".repeat(8),
		"a12".repeat(8), "a13".repeat(8), "a14".repeat(8), "a15".repeat(8),
		"a16".repeat(8), "a17".repeat(8)
	)
}

test "high-arity interface thunks, bound methods, and adapted 18-param functions do not overflow or leak" {
	impl WideOps := WideImpl(label: "wide-label-".repeat(4))
	bound := impl.pick18
	got := bound(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17)
	expect_equal(got, "wide-label-".repeat(4))?

	total := impl.sum32(
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1
	)
	expect_equal(total, 32)?
	expect_equal(invoke_owned18(borrow18), 18 * 24)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
