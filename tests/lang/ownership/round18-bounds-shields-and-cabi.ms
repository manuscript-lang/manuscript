// conform: tags=ownership,closures,tier-core
// conform: phase=test
// ms: allow_effect ffi

import (
	CInt, CShort, CSize, Ptr, c_fn from "@std/c.ms",
	panic from "@std/core.ms",
	expect_equal, expect_fault, expect_true from "@std/test/test.ms",
)

extern fn calloc(count, size CSize) Ptr[Int]?

extern fn free(ptr Ptr[Int]?) Void

// --- Bug 4: hir_lower_bound.c resource closers (POD & non-POD defaults, adapt, unwind) ---

type PodRes {
	id Int
	log Ptr[Int]
}

fn move PodRes.close() Void! {
	prev := self.log.read()
	self.log.write(prev * 100 + self.id)
	return ok()
}

type HeapRes {
	id Int
	tag String
	log Ptr[Int]
}

fn move HeapRes.close() Void! {
	prev := self.log.read()
	self.log.write(prev * 100 + self.id)
	return ok()
}

fn make_pod(id Int, log Ptr[Int]) PodRes => PodRes(id: id, log: log)

fn make_heap(id Int, log Ptr[Int]) HeapRes => HeapRes(id: id, tag: f"h-{id}", log: log)

fn boom_int() Int {
	panic("default boom")
	return 0
}

fn use_pod_def(log Ptr[Int], r &PodRes = make_pod(11, log)) Int => r.id

fn use_heap_def(log Ptr[Int], h &HeapRes = make_heap(12, log)) Int => h.id

fn take_pod_and_boom(
	log Ptr[Int], r PodRes = make_pod(21, log), x Int = boom_int()
) Int => (r.id + x)

fn take_heap_and_boom(
	log Ptr[Int], h HeapRes = make_heap(22, log), x Int = boom_int()
) Int => (h.id + x)

fn call_move_pod(f fn(Ptr[Int], PodRes) Int, log Ptr[Int], r PodRes) Int => f(log, r)

fn call_move_heap(f fn(Ptr[Int], HeapRes) Int, log Ptr[Int], h HeapRes) Int => f(log, h)

test "bound default POD and heap resources run close() on call, adapt, and unwind" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	log := raw

	// Unlifted borrowed default POD & heap resources must close after fn_val call.
	log.write(0)

	fp := use_pod_def
	expect_equal(fp(log), 11)?
	expect_equal(log.read(), 11)?
	log.write(0)

	fh := use_heap_def
	expect_equal(fh(log), 12)?
	expect_equal(log.read(), 12)?

	// Adapted fn(Opt[Res]) -> fn(Res) must close moved POD & heap args.
	log.write(0)
	expect_equal(call_move_pod(use_pod_def, log, make_pod(31, log)), 31)?
	expect_equal(log.read(), 31)?
	log.write(0)
	expect_equal(call_move_heap(use_heap_def, log, make_heap(32, log)), 32)?
	expect_equal(log.read(), 32)?

	// Unwind in a later default argument must close earlier moved POD & heap defaults.
	log.write(0)

	fbp := take_pod_and_boom
	void expect_fault(() => { void fbp(log) }, "default boom")?
	expect_equal(log.read(), 21)?
	log.write(0)

	fbh := take_heap_and_boom
	void expect_fault(() => { void fbh(log) }, "default boom")?
	expect_equal(log.read(), 22)?
	free(log)
}

// --- Bug 3: sm_shields must preserve shield around impure custom clone() during unwind ---

type CustomCloner {
	label String
	copies Ptr[Int]
}

fn CustomCloner.clone() CustomCloner {
	// Calls a function inside custom clone while unwinding; must run under shield.
	self.copies.write(self.copies.read() + 1)
	return CustomCloner(label: self.label.clone() + "!", copies: self.copies)
}

type ShieldGuard {
	item CustomCloner
}

fn move ShieldGuard.close() Void! {
	dup := self.item.clone()
	if dup.label.length() == 0 { panic("unreachable") }
	return ok()
}

test "shielded closer running custom clone() survives fault unwind" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	ptr := raw
	ptr.write(0)

	void expect_fault(
		() => {
			guard := ShieldGuard(item: CustomCloner(label: "ok", copies: ptr))
			void guard.item.label.length()
			panic("trigger unwind")
		},
		"trigger unwind",
	)?

	expect_equal(ptr.read(), 1)?
	free(ptr)
}

// --- Bug 1 & Bug 2: var_noalias & mir_is_plain_memory with extern union and var Ptr ---

extern union PtrOrInt {
	ptr Ptr[Int]?
	raw Int
}

fn write_through_union(u PtrOrInt, var x &Int) Int {
	var total = 0

	for i in 0..4 {
		x += 1

		p := u.ptr
		if p != null { p.write(p.read() + 10) }
		total += x
	}

	return total
}

fn write_through_var_ptr(var p &Ptr[Int]?, var x &Int) Int {
	var total = 0

	for i in 0..4 {
		x += 1

		q := p
		if q != null { q.write(q.read() + 10) }
		total += x
	}

	return total
}

test "extern union and var pointer params do not miscompile loops" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	raw.write(0)

	u := PtrOrInt(ptr: raw)
	var x = 1
	total := write_through_union(u, x)
	expect_equal(x, 5)?
	expect_equal(raw.read(), 40)?
	expect_equal(total, 14)?

	var p Ptr[Int]? = raw
	var y = 1
	total2 := write_through_var_ptr(p, y)
	expect_equal(y, 5)?
	expect_equal(raw.read(), 80)?
	expect_equal(total2, 14)?
	free(raw)
}

// --- Bug 6: c_fn callback with >8 Int32, >8 Float32, and narrow scalar stack args ---

fn sum10_i32(
	a1, a2, a3, a4, a5, a6, a7, a8, a9, a10 CInt
) CInt => a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10

fn sum10_f32(
	a1, a2, a3, a4, a5, a6, a7, a8, a9, a10 Float32
) Float32 => a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10

fn sum10_narrow(a1, a2, a3, a4, a5, a6, a7, a8 Int8, a9 CShort, a10 Bool) CShort {
	s := (
		a1.to_int16() + a2.to_int16() + a3.to_int16() + a4.to_int16() + a5.to_int16()
		+ a6.to_int16() + a7.to_int16() + a8.to_int16() + a9
	)
	return if a10 { s } else { -s }
}

test "c_fn callbacks pass >8 narrow int and Float32 parameters via C ABI" {
	fi := c_fn(sum10_i32)
	expect_equal(fi(1, 2, 3, 4, 5, 6, 7, 8, 9, 10), 55)?

	ff := c_fn(sum10_f32)
	expect_true(ff(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0) == 55.0)?

	fnarrow := c_fn(sum10_narrow)
	expect_equal(fnarrow(1, -2, 3, -4, 5, -6, 7, -8, 100, true), 96)?
	expect_equal(fnarrow(1, -2, 3, -4, 5, -6, 7, -8, 100, false), -96)?
}
