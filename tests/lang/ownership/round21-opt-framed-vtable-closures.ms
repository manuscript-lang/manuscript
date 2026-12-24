// conform: tags=ownership,tier-core
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	expect_equal from "@std/test/test.ms",
)

// Bug 1: opt_copyelim must not drop clone of a borrowed &String field inside an owned
// record.
type ViewHolder {
	s &String
	tag String
}

test "opt_copyelim preserves clone of borrowed field after owner mutation" {
	var owner = "abcdefghijklmnopqrstuvwxyz-1234567890"
	h := ViewHolder(s: owner, tag: "holder-1234567890-abcdef")
	copy := h.s.clone()
	owner = "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz"

	clobber := "YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY"
	expect_equal(copy, "abcdefghijklmnopqrstuvwxyz-1234567890")?
	expect_equal(owner, "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz")?
	expect_equal(clobber.length(), 39)?
}

// Bug 2: framed_values must not stack-allocate borrowed interface box whose method
// returns &Inner.
type Inner {
	x, y Int
	label String
}

interface HasInner {
	hold fn get() &Inner
}

type BoxHolder {
	inner Inner
}

fn hold BoxHolder.get() &Inner {
	return self.inner
}

fn via_iface(hold x &HasInner) &Inner {
	return x.get()
}

fn fetch_inner(hold h &BoxHolder) &Inner {
	return via_iface(h)
}

fn stomp_stack(n Int) Int {
	a := n + 1
	b := a * 3
	c := b + 7
	return a + b + c
}

test "borrowed interface returning place reference does not use stack-framed box" {
	h := BoxHolder(
		inner: Inner(x: 42, y: 99, label: "long-heap-label-1234567890-abcdef")
	)
	ref := fetch_inner(h)
	void stomp_stack(12345)
	expect_equal(ref.x, 42)?
	expect_equal(ref.y, 99)?
	expect_equal(ref.label, "long-heap-label-1234567890-abcdef")?
}

// Bug 3: vtable thunk for interface method returning &Iface must not heap-clone and
// leak.
interface Voice {
	fn speak() UInt
}

interface Picker {
	hold fn pick(hold other &Voice) &Voice
}

type Dog {
	name String
}

fn Dog.speak() UInt => self.name.length()

fn hold Dog.pick(hold other &Voice) &Voice => other

fn call_pick(p &Picker, v &Voice) UInt {
	return p.pick(v).speak()
}

test "vtable thunk returning borrowed interface does not leak cloned box" {
	a := Dog(name: "alpha-long-heap-string-1234567890-abcdef")
	b := Dog(name: "beta-long-heap-string-1234567890-abcdefg")
	var total UInt = 0

	for i in 0..8 {
		void i
		total += call_pick(a, b)
	}

	expect_equal(total, 8 * 40)?
}

// Bug 6 (lowering half): moved var resource reassigned inside a promise drops old value
// cleanly.
type Token {
	id String
}

fn move Token.close() Void! {
	return ok(void)
}

test "moved var resource reassigned inside promise does not leak" {
	var tok = Token(id: "first-token-long-heap-string-1234567890")

	p := promise(
		() => {
			tok = Token(id: "second-token-long-heap-string-123456789")
			return ok(tok.id.length())
		}
	)

	expect_equal(p.wait()?, 39)?
}
