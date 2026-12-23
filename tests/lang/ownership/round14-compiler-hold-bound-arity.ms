// conform: tags=ownership,tier-core
// conform: phase=run

import (
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
)

type Holder {
	name String
}

interface Named {
	fn label() &String
}

fn Holder.label() &String {
	return self.name
}

fn make_holder(tag String) Holder {
	return Holder(name: "held-" + tag)
}

fn peek_default(hold h &Holder = make_holder("default")) &String {
	return h.name
}

fn peek_opt(hold h &Holder? = null) &String {
	if h == null {
		return "none"
	}
	return h.name
}

fn peek_iface(hold n &Named) &String {
	return n.label()
}

interface ViewStore {
	fn peek_def(hold h &Holder = make_holder("iface-def")) &String
	fn entry(key String) &String
}

type MapStore {
	a, b String
}

fn MapStore.peek_def(hold h &Holder = make_holder("iface-def")) &String {
	return h.name
}

fn MapStore.entry(key String) &String {
	if key == "a" {
		return self.a
	}
	return self.b
}

type TrackedRes {
	label String
	closed Bool = false
}

fn move TrackedRes.close() Void! {
	self.closed = true
	return ok(void)
}

fn boom_int() Int {
	panic("field default boom")
}

type ResWithDefault {
	res TrackedRes
	n Int = boom_int()
}

fn make_panicking_res() Int! {
	_r := ResWithDefault(res: TrackedRes(label: "heap-" + "resource"))
	return ok(_r.n)
}

fn twenty_defaults(
	a0 String = "d" + "0", a1 String = "d" + "1", a2 String = "d" + "2",
	a3 String = "d" + "3", a4 String = "d" + "4", a5 String = "d" + "5",
	a6 String = "d" + "6", a7 String = "d" + "7", a8 String = "d" + "8",
	a9 String = "d" + "9", a10 String = "d" + "10", a11 String = "d" + "11",
	a12 String = "d" + "12", a13 String = "d" + "13", a14 String = "d" + "14",
	a15 String = "d" + "15", a16 String = "d" + "16", a17 String = "d" + "17",
	a18 String = "d" + "18", a19 String = "d" + "19"
) UInt64 {
	return (
		a0.length() + a1.length() + a2.length() + a3.length() + a4.length()
		+ a5.length() + a6.length() + a7.length() + a8.length() + a9.length()
		+ a10.length() + a11.length() + a12.length() + a13.length() + a14.length()
		+ a15.length() + a16.length() + a17.length() + a18.length() + a19.length()
	)
}

fn main() Void {
	// 1. Direct call with defaulted hold param (both local binding and inline temp)
	s1 := peek_default()
	print(s1)
	print(peek_default())

	// 2. Direct call with converted hold param (Opt wrap + interface boxing)
	h := make_holder("live")
	s2 := peek_opt(h)
	print(s2)
	print(peek_opt(h))

	s3 := peek_iface(h)
	print(s3)
	print(peek_iface(h))

	// 3. Lifted function value and lambda with defaulted hold param
	f := peek_default
	print(f())
	print(f(h))

	lam := fn(hold x &Holder = make_holder("lam")) &String => x.name
	print(lam())
	print(lam(h))

	// 4. Interface method with defaulted hold param + place-returning direct & bound method
	store ViewStore := MapStore(a: "alpha-" + "val", b: "beta-" + "val")
	print(store.peek_def())
	print(store.entry("a"))

	get_entry := store.entry
	print(get_entry("a"))
	print(get_entry("b"))

	// 5. Record with Closeable field holding heap String when later field default panics
	r := promise(() => make_panicking_res()).wait()
	print(r.is_error())

	// 6. 20 defaulted heap String arguments (> 16 conv_drops cap)
	print(twenty_defaults())
}
