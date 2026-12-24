// conform: tags=ownership,closures,interfaces,tier-core
// conform: phase=test
// ms: allow_effect ffi

import (
	CSize, Ptr, pointer_to from "@std/c.ms",
	panic from "@std/core.ms",
	expect_equal, expect_fault, expect_true from "@std/test/test.ms",
)

extern fn calloc(count, size CSize) Ptr[Int]?

extern fn free(ptr Ptr[Int]?) Void

// --- Bug 1: Array[CloseableCStruct, N] inline MK_TYPE close_parts ---

extern type CRes {
	id Int
	log Ptr[Int]?
}

fn move CRes.close() Void! {
	lg := self.log
	if lg != null {
		prev := lg.read()
		lg.write(prev * 10 + self.id)
	}
	return ok()
}

test "Array of Closeable C structs closes elements in reverse without crashing" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }
	log := raw
	log.write(0)
	if true {
		arr Array[CRes, 2] := [CRes(id: 1, log: log), CRes(id: 2, log: log)]
		expect_equal(arr[0].id, 1)?
		expect_equal(arr[1].id, 2)?
	}
	expect_equal(log.read(), 21)?
	free(log)
}

// --- Bug 3: opaque extern type (MIR_PTR) closers and opt<ptr> non-collision with Ptr[Void]? ---

extern type OpaqueRes

extern fn memmove(dst Ptr[Int], src Ptr[Int], n CSize) OpaqueRes

extern fn memcpy(dst OpaqueRes, src Ptr[Int], n CSize) Ptr[Int]?

extern fn memset(dst Ptr[Int], ch Int, n CSize) Ptr[Void]?

fn move OpaqueRes.close() Void! {
	var zero = 0
	p := memcpy(self, pointer_to(zero), 0)
	if p != null { p.write(p.read() + 1) }
	return ok()
}

fn borrow_opaque(h &OpaqueRes) Int => 7

fn call_move_opaque(f fn(OpaqueRes) Int, h OpaqueRes) Int => f(h)

fn borrow_opaque_opt(h &OpaqueRes?) Int => if h != null { 1 } else { 0 }

fn call_move_opaque_opt(f fn(OpaqueRes?) Int, h OpaqueRes?) Int => f(h)

fn borrow_raw_opt(p &Ptr[Void]?) Int => if p != null { 2 } else { 0 }

fn call_move_raw_opt(f fn(Ptr[Void]?) Int, p Ptr[Void]?) Int => f(p)

fn boom_int() Int {
	panic("opaque default boom")
	return 0
}

fn take_opaque_and_boom(h OpaqueRes, x Int = boom_int()) Int => x

fn fail_int() Int! {
	return error(Error("default fail"))
}

fn take_opaque_fallible(h OpaqueRes, x Int = fail_int()?) Int! {
	return ok(x)
}

test "opaque extern resource closes on adapt and unwind without colliding with Ptr[Void]?" {
	raw1 := calloc(1, 8)
	raw2 := calloc(1, 8)
	expect_true(raw1 != null and raw2 != null)?
	if raw1 == null or raw2 == null { return ok() }
	log1 := raw1
	log2 := raw2

	// 1. OpaqueRes? lowered first, then moved into borrowing fn adapter -> must close.
	log1.write(0)
	h_opt OpaqueRes? := memmove(log1, log1, 0)
	expect_equal(call_move_opaque_opt(borrow_opaque_opt, h_opt), 1)?
	expect_equal(log1.read(), 1)?

	// 2. Ptr[Void]? moved into borrowing fn adapter -> must NOT run OpaqueRes.close!
	log2.write(99)
	p_opt Ptr[Void]? := memset(log2, 0, 0)
	expect_equal(call_move_raw_opt(borrow_raw_opt, p_opt), 2)?
	expect_equal(log2.read(), 99)?

	// 3. Direct OpaqueRes (MIR_PTR) moved into borrowing fn adapter -> must close.
	log1.write(0)
	h_direct := memmove(log1, log1, 0)
	expect_equal(call_move_opaque(borrow_opaque, h_direct), 7)?
	expect_equal(log1.read(), 1)?

	// 4. Direct OpaqueRes moved before panicking default arg -> must close on unwind.
	log1.write(0)
	void expect_fault(() => {
		h_unw := memmove(log1, log1, 0)
		void take_opaque_and_boom(h_unw)
	}, "opaque default boom")?
	expect_equal(log1.read(), 1)?

	// 5. Direct OpaqueRes moved before fallible `?` default arg -> must close on err.
	log1.write(0)
	h_err := memmove(log1, log1, 0)
	r := take_opaque_fallible(h_err)
	failed := match r {
		ok(_) => false
		error(_) => true
	}
	expect_true(failed)?
	expect_equal(log1.read(), 1)?

	free(log1)
	free(log2)
}

// --- Bug 5: assigning to a borrowed interface field (Holder { g &Greeter }) ---

interface Greeter {
	fn greet() String
}

type Bot {
	name String
}

fn Bot.greet() String => f"hi:{self.name}"

type Holder {
	g &Greeter
}

fn Holder.rebind(hold g &Greeter) Holder => Self(g: g)

fn wrap_holder(hold g &Greeter) Holder => Holder(g: g)

fn pass_framed(hold b &Bot) Holder => wrap_holder(b)

fn pass_framed_self(hold h &Holder, hold b &Bot) Holder => h.rebind(b)

test "reassigning borrowed interface field drops old box and boxes views safely" {
	var b1 = Bot(name: "alpha")
	var b2 = Bot(name: "beta")
	var b3 = Bot(name: "gamma")
	var g4 Greeter = Bot(name: "delta")
	var h = Holder(g: b1)
	expect_equal(h.g.greet(), "hi:alpha")?

	// Direct overwrite with concrete value while b2 stays live (drops old box, stores fresh owned box).
	h.g = b2
	expect_equal(h.g.greet(), "hi:beta")?
	expect_equal(b2.greet(), "hi:beta")?

	// Copy from another Holder's borrowed interface field (no double-free).
	h2 := Holder(g: b3)
	h.g = h2.g
	expect_equal(h.g.greet(), "hi:gamma")?
	expect_equal(h2.g.greet(), "hi:gamma")?

	// Self-assignment (boxes first, drops old, no UAF/double-free).
	h.g = h.g
	expect_equal(h.g.greet(), "hi:gamma")?

	// Reassign from an existing Greeter interface value (must drop old and fresh-box).
	h.g = g4
	expect_equal(h.g.greet(), "hi:delta")?

	// Framed stack view passed to helper constructors (including Self(...)) must survive return.
	h3 := pass_framed(b1)
	expect_equal(h3.g.greet(), "hi:alpha")?
	h4 := pass_framed_self(h, b1)
	expect_equal(h4.g.greet(), "hi:alpha")?
}
