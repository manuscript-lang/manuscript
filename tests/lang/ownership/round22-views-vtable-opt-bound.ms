// conform: tags=testing
// conform: phase=test
// Regression tests for Round 22 Batch A compiler soundness & memory-safety fixes:
// 1. ret_view returning borrowed &Iface? or narrowed/deref'd &Iface does not double-free
// 2. Multi-conversion (narrow/deref/optional-wrap) interface views and RefHolder calls do not UAF
// 3. opt_copyelim preserves .clone() of MK_REF (&Record) fields after owner reassignment
// 4. User-defined interface clone() dispatches through vtable / concrete method (not hijacked)
// 5. opt_lastuse keeps owner alive for ViewHolder/RefHolder returned by interface methods & closures
// 6. lower_vtable method_thunk adapts nullable place-returning methods and MIR_PTR params safely
// 7. Bound method values on monomorphized generic interface bounds (T: Interface) work cleanly
import expect_equal, expect_true from "@std/test/test.ms"

// ---- 1. ret_view returning borrowed &Iface? / narrowed &Iface ----

interface Voice {
	fn speak() UInt
}

type Dog {
	name String
}

fn Dog.speak() UInt {
	return self.name.length()
}

fn pass_opt_voice(hold v &Voice?) &Voice? {
	return v
}

fn wrap_opt_voice(hold v &Voice) &Voice? {
	return v
}

fn unwrap_voice(hold v &Voice?, hold fb &Voice) &Voice {
	if v != null { return v }
	return fb
}

test "ret_view borrowed optional and narrowed interface returns do not double-free" {
	a Voice? := Dog(name: "alpha-long-heap-string-1234567890-abcdef")
	b := pass_opt_voice(a)
	expect_true(b != null)?
	if b != null { expect_equal(b.speak(), 40)? }

	c Voice := Dog(name: "gamma-long-heap-string-1234567890-abcdef")
	d := wrap_opt_voice(c)
	expect_true(d != null)?
	if d != null { expect_equal(d.speak(), 40)? }

	fb Voice := Dog(name: "fallback-long-heap-string-1234567890-xyz")
	e := unwrap_voice(a, fb)
	expect_equal(e.speak(), 40)?
}

// ---- 2. Multi-conversion/optional interface views & RefHolder returns ----

type Inner {
	x, y Int
	label String
}

type RefHolder {
	r &Inner
}

interface HasInner {
	hold fn get() &Inner
	hold fn holder() RefHolder
}

type BoxHolder {
	inner Inner
}

fn hold BoxHolder.get() &Inner {
	return self.inner
}

fn hold BoxHolder.holder() RefHolder {
	return RefHolder(r: self.inner)
}

type BoxRefWrap {
	b &BoxHolder
}

fn via_iface(hold x &HasInner) &Inner {
	return x.get()
}

fn via_iface_opt(hold x &HasInner?, hold fb &Inner) &Inner {
	if x != null { return x.get() }
	return fb
}

fn via_iface_holder(hold x &HasInner) RefHolder {
	return x.holder()
}

fn fetch_opt_box(hold b &BoxHolder?, hold fb &Inner) &Inner {
	if b != null { return via_iface(b) }
	return fb
}

fn fetch_ref_wrap(hold w &BoxRefWrap) &Inner {
	return via_iface(w.b)
}

test "multi-conversion and RefHolder interface views do not UAF" {
	fb := Inner(x: 1, y: 2, label: "fallback-heap-string-1234567890-abcdef")
	h := BoxHolder(
		inner: Inner(
			x: 42, y: 99, label: "payload-heap-string-1234567890-abcdef"
		)
	)
	var opt_h &BoxHolder? = h
	got1 := fetch_opt_box(opt_h, fb)
	clobber1 := "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX"
	expect_equal(got1.x, 42)?
	expect_equal(got1.label, "payload-heap-string-1234567890-abcdef")?
	expect_equal(clobber1.length(), 40)?

	w := BoxRefWrap(b: h)
	got2 := fetch_ref_wrap(w)
	expect_equal(got2.y, 99)?
	expect_equal(got2.label, "payload-heap-string-1234567890-abcdef")?

	got3 := via_iface_opt(h, fb)
	expect_equal(got3.x, 42)?
	expect_equal(got3.label, "payload-heap-string-1234567890-abcdef")?

	rh := via_iface_holder(h)
	clobber2 := "YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY"
	expect_equal(rh.r.x, 42)?
	expect_equal(rh.r.label, "payload-heap-string-1234567890-abcdef")?
	expect_equal(clobber2.length(), 40)?
}

// ---- 3. opt_copyelim preserves clone of MK_REF field ----

type StrBox {
	s String
}

type RefBoxHolder {
	b &StrBox
	tag String
}

test "opt_copyelim preserves clone of MK_REF field after owner reassignment" {
	var owner = StrBox(s: "abcdefghijklmnopqrstuvwxyz-1234567890")
	h := RefBoxHolder(b: owner, tag: "holder-1234567890-abcdef")
	copy := h.b.clone()
	owner = StrBox(s: "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz")

	clobber := "YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY"
	expect_equal(copy.s, "abcdefghijklmnopqrstuvwxyz-1234567890")?
	expect_equal(owner.s, "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz")?
	expect_equal(clobber.length(), 39)?
}

// ---- 4. User-defined interface clone() dispatches properly ----

interface Duplicator {
	fn clone() Self
	fn value() Int
}

type DupCounter {
	n Int
}

fn DupCounter.clone() DupCounter {
	return DupCounter(n: self.n + 100)
}

fn DupCounter.value() Int {
	return self.n
}

interface MutClone {
	var fn clone() Self
	fn count() Int
}

type MutCounter {
	n Int
}

fn var MutCounter.clone() MutCounter {
	self.n += 1
	return MutCounter(n: self.n * 10)
}

fn MutCounter.count() Int {
	return self.n
}

fn run_mut_clone[T MutClone](var x &T) Int {
	y := x.clone()
	return x.count() + y.count()
}

test "user-defined interface clone dispatches through vtable and generic method" {
	c Duplicator := DupCounter(n: 1)
	d := c.clone()
	expect_equal(d.value(), 101)?

	var mc = MutCounter(n: 2)
	expect_equal(run_mut_clone(mc), 33)?
}

// ---- 5. opt_lastuse keeps owner alive for ViewHolder from iface method & closure ----

type ViewHolder {
	s &String
}

interface HasView {
	hold fn view(hold s &String) ViewHolder
}

type ViewImpl { }

fn hold ViewImpl.view(hold s &String) ViewHolder {
	return ViewHolder(s: s)
}

fn make_view(hold s &String) ViewHolder {
	return ViewHolder(s: s)
}

test "opt_lastuse keeps owner alive for ViewHolder returned by interface method and closure" {
	impl HasView := ViewImpl()
	a := "abcdefghijklmnopqrstuvwxyz-"
	b := "1234567890"
	s := a + b
	vh := impl.view(s)
	clobber := "YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY"
	expect_equal(vh.s, "abcdefghijklmnopqrstuvwxyz-1234567890")?
	expect_equal(clobber.length(), 37)?

	f := make_view
	s2 := a + b
	vh2 := f(s2)
	clobber2 := "ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ"
	expect_equal(vh2.s, "abcdefghijklmnopqrstuvwxyz-1234567890")?
	expect_equal(clobber2.length(), 37)?
}

// ---- 6. lower_vtable method_thunk adapts nullable place-returning method & params ----

type BigItem {
	a, b Int
	label String
}

interface BigGetter {
	fn maybe(present Bool) BigItem?
}

type BigHolder {
	item BigItem
}

fn hold BigHolder.maybe(present Bool) &BigItem? {
	if present { return self.item }
	return null
}

test "nullable place-returning method implements owned optional interface method" {
	g BigGetter := BigHolder(
		item: BigItem(
			a: 7, b: 8, label: "big-item-heap-string-1234567890-abcdef"
		)
	)
	none_val := g.maybe(false)
	expect_true(none_val == null)?

	some_val := g.maybe(true)
	expect_true(some_val != null)?

	if some_val != null {
		expect_equal(some_val.a, 7)?
		expect_equal(some_val.label, "big-item-heap-string-1234567890-abcdef")?
	}
}

// ---- 7. Bound method value on generic interface bound ----

interface Greeter {
	fn greet(prefix String = "hi") String
}

type Person {
	name String
}

fn Person.greet(prefix String = "hi") String {
	return f"{prefix} {self.name}"
}

fn call_bound_greet[T Greeter](x T) String {
	f := x.greet
	return f("hello") + "/" + f()
}

test "bound method on generic interface bound resolves concrete method" {
	expect_equal(call_bound_greet(Person(name: "ada")), "hello ada/hi ada")?
}
