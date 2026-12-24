// conform: tags=ownership,tier-core
// conform: phase=test
// ms: allow_effect ffi
import (
	CSize, Ptr from "@std/c.ms",
	panic from "@std/core.ms",
	expect_equal, expect_false, expect_fault, expect_true from "@std/test/test.ms",
)

extern fn calloc(count, size CSize) Ptr[Int]?

extern fn free(ptr Ptr[Int]?) Void

// --- C2: Type-set member projection in-place mutation without UAF, double-close, or lost update ---
type TrackedInner {
	name String
	log Ptr[Int]?
}

fn move TrackedInner.close() Void! {
	lg := self.log
	if lg != null {
		lg.write(lg.read() + 1)
	}
	return ok()
}

type WrapA {
	inner TrackedInner
	items List[Int]
}

type WrapB {
	inner TrackedInner
	items List[Int]
}

type AnyWrap = WrapA | WrapB

fn mutate_wrap[T AnyWrap](var w &T, suffix String, n Int) Void {
	w.inner.name += suffix
	w.items.append(n)
}

// --- C4: Conditional move into fixed-size C-struct Array[Fd, 2] closes each element once ---
extern type Fd {
	id Int
	log Ptr[Int]?
}

fn move Fd.close() Void! {
	lg := self.log
	if lg != null {
		lg.write(lg.read() * 10 + self.id)
	}
	return ok()
}

fn c4_conditional_array(cond Bool, log Ptr[Int]?) Void {
	a := Fd(id: 1, log: log)
	b := Fd(id: 2, log: log)

	if cond {
		arr Array[Fd, 2] := [a, b]
		_ := arr[0].id + arr[1].id
	}
}

// --- C5: In-flight owned arguments drop cleanly when a later argument's clone panics ---
interface Animal {
	fn name() String
}

type Dog {
	tag String
	arm Bool
}

fn Dog.clone() Dog {
	if self.arm { panic("dog clone boom") }
	return Dog(self.tag.clone(), self.arm)
}

fn Dog.name() String => self.tag.clone()

type Kennel {
	dog Dog
}

fn hold Kennel.best() &Animal => self.dog

type Pair {
	label String
	pet Animal
}

fn take_two(label String, pet Animal) UInt64 => label.length() + pet.name().length()

interface Consumer {
	fn consume_two(label String, pet Animal) UInt64
}

type Sink {
	tag String
}

fn Sink.consume_two(
	label String, pet Animal
) UInt64 => (self.tag.length() + label.length() + pet.name().length())

fn c5_ctor_unwind(k &Kennel) Void {
	a := k.best()
	p := Pair("ctor" + "-arg", a)
	_ := p.label.length()
}

fn c5_direct_call_unwind(k &Kennel) Void {
	a := k.best()
	_ := take_two("direct" + "-arg", a)
}

fn c5_iface_call_unwind(k &Kennel) Void {
	c Consumer := Sink("sink" + "!")
	a := k.best()
	_ := c.consume_two("iface" + "-arg", a)
}

fn c5_closure_call_unwind(k &Kennel) Void {
	captured := "cap" + "!"
	f := fn(
		label String, pet Animal
	) UInt64 => (captured.length() + label.length() + pet.name().length())
	a := k.best()
	_ := f("closure" + "-arg", a)
}

fn c5_list_lit_unwind(k &Kennel) Void {
	ok_a Animal := Dog("ok" + "!", false)
	a := k.best()
	xs := [ok_a, a]
	_ := xs.length()
}

fn c5_array_lit_unwind(k &Kennel) Void {
	ok_a Animal := Dog("ok" + "!", false)
	a := k.best()
	arr Array[Animal, 2] := [ok_a, a]
	_ := arr[0].name().length()
}

// --- C7: Interface mismatch thunk releases all owned move parameters and closes resources ---
type Token {
	id Int
	log Ptr[Int]?
}

fn move Token.close() Void! {
	lg := self.log
	if lg != null {
		lg.write(lg.read() + self.id)
	}
	return ok()
}

interface Matcher {
	fn check(label String, tok Token, other &Self) Bool
}

type MatchA {
	v Int
}

fn MatchA.check(label String, tok Token, other &MatchA) Bool {
	_ := label
	_ := tok
	return self.v == other.v
}

type MatchB {
	v Int
}

fn MatchB.check(label String, tok Token, other &MatchB) Bool {
	_ := label
	_ := tok
	return self.v == other.v
}

test "C2 type-set nested mutation updates in place and closes resource once" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	lp := raw
	lp.write(0)

	if true {
		var wa = WrapA(TrackedInner("a" + "0", lp), [1, 2])
		mutate_wrap(wa, "-upd", 3)
		expect_equal(wa.inner.name, "a0-upd")?
		expect_equal(wa.items.length(), 3)?
		expect_equal(wa.items[2], 3)?

		var wb = WrapB(TrackedInner("b" + "0", lp), [10])
		mutate_wrap(wb, "-upd", 20)
		expect_equal(wb.inner.name, "b0-upd")?
		expect_equal(wb.items.length(), 2)?
		expect_equal(wb.items[1], 20)?
	}

	expect_equal(lp.read(), 2)?
	free(lp)
}

test "C4 conditional move into fixed-size C-struct Array closes each element exactly once" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	lp := raw
	lp.write(0)
	c4_conditional_array(true, lp)
	expect_equal(lp.read(), 21)?
	lp.write(0)
	c4_conditional_array(false, lp)
	expect_equal(lp.read(), 21)?
	free(lp)
}

test "C5 in-flight owned arguments drop cleanly when a later argument clone unwinds" {
	k := Kennel(Dog("arm" + "!", true))
	void expect_fault(() => c5_ctor_unwind(k))?
	void expect_fault(() => c5_direct_call_unwind(k))?
	void expect_fault(() => c5_iface_call_unwind(k))?
	void expect_fault(() => c5_closure_call_unwind(k))?
	void expect_fault(() => c5_list_lit_unwind(k))?
	void expect_fault(() => c5_array_lit_unwind(k))?
}

test "C7 interface mismatch thunk drops moved strings and closes moved resources" {
	raw := calloc(1, 8)
	expect_true(raw != null)?
	if raw == null { return ok() }

	lp := raw
	lp.write(0)

	a Matcher := MatchA(1)
	b Matcher := MatchB(1)
	a2 Matcher := MatchA(1)
	expect_false(a.check("mismatch" + "-str", Token(10, lp), b))?
	expect_equal(lp.read(), 10)?
	expect_true(a.check("match" + "-str", Token(5, lp), a2))?
	expect_equal(lp.read(), 15)?
	free(lp)
}
