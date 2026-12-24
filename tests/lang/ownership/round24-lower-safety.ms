// conform: tags=ownership,tier-core
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
	expect_equal, expect_fault, expect_true from "@std/test/test.ms",
)

interface Animal {
	fn speak() String
}

type Dog {
	name String
	arm Bool
}

fn Dog.clone() Dog {
	if self.arm { panic("dog clone boom") }
	return Dog(self.name.clone(), self.arm)
}

fn Dog.speak() String => self.name.clone()

type Kennel {
	dog Dog
	has Bool
}

fn hold Kennel.best() &Animal => self.dog

fn hold Kennel.maybe_best() &Animal? {
	if self.has { return self.dog }
	return null
}

fn take_animal_and_panic(a Animal) Void {
	_ := a.speak()
	panic("take boom")
}

fn c2_cond_move(cond Bool) Void {
	k := Kennel(Dog("rex" + "!", false), true)
	a := k.best()
	if cond {
		take_animal_and_panic(a)
	}
}

fn c2_opt_move() Void {
	k := Kennel(Dog("rex" + "!", false), true)
	m := k.maybe_best()
	if m != null {
		take_animal_and_panic(m)
	}
}

fn c2_clone_unwind(cond Bool) Void {
	k := Kennel(Dog("rex" + "!", true), true)
	a := k.best()
	if cond {
		take_animal_and_panic(a)
	}
}

type Bomb {
	msg String
	arm Bool
}

fn Bomb.clone() Bomb {
	if self.arm { panic("bomb clone boom") }
	return Bomb(self.msg.clone(), self.arm)
}

fn Bomb.hash() Int => self.msg.hash()

fn Bomb.equals(other &Bomb) Bool => self.msg == other.msg

type Holder {
	b Bomb
}

fn hold Holder.get() &Bomb => self.b

fn c3_assign_move_unwind() Void {
	k := Kennel(Dog("arm" + "!", true), true)
	extra := "leaked" + "-assign"
	a := k.best()
	var b Animal = a
	_ := b.speak()
	_ := extra.length()
}

fn c3_return_move_unwind(hold k &Kennel) Animal {
	extra := "leaked" + "-return"
	a := k.best()
	_ := extra.length()
	return a
}

fn copy_bytes_borrowed(xs &List[UInt8]) Bytes => Bytes(xs)

fn copy_bytes_ints(xs &List[Int]) Bytes => Bytes(xs)

fn c4_set_move_then_panic(xs List[String]) Set[String] {
	s := Set(xs)
	panic("set panic")
	return s
}

fn c4_set_temp_clone_panic() Set[Bomb] {
	return Set([Bomb("ok" + "!", false), Bomb("arm" + "!", true)])
}

type Door {
	tag String
}

fn move Door.close() Void! => error(Error("door closed"))

type Window {
	tag String
}

fn move Window.close() Void! => ok()

type Portal = Door | Window

fn peek_temp[T Portal](make fn() T) String! => ok(make().tag)

type InnerRes {
	id Int
}

fn move InnerRes.close() Void! => ok()

type WrapA {
	inner InnerRes
}

type WrapB {
	inner InnerRes
}

type AnyWrap = WrapA | WrapB

fn peek_inner_id[T AnyWrap](make fn() T) Int => make().inner.id

test "C2 slot-backed ret_view interface move does not double-free on unwind" {
	void expect_fault(() => c2_cond_move(true))?
	void expect_fault(() => c2_opt_move())?
	void expect_fault(() => c2_clone_unwind(true))?
}

test "C3 live SSA locals drop when moving borrowed local unwinds on clone" {
	void expect_fault(() => c3_assign_move_unwind())?

	void expect_fault(
		() => {
			k := Kennel(Dog("arm" + "!", true), true)
			_ := c3_return_move_unwind(k)
		}
	)?
}

test "C4 Bytes and Set constructors borrow input list without UAF, double-free, or unwind leak" {
	xs List[UInt8] := [1, 2, 3, 4]
	b1 := copy_bytes_borrowed(xs)
	expect_equal(xs.length(), 4)?
	expect_equal(xs[0], b'\x01')?
	expect_equal(b1.length(), 4)?
	expect_equal(b1[3], b'\x04')?

	ints := [65, 66, 67]
	b2 := copy_bytes_ints(ints)
	expect_equal(ints.length(), 3)?
	expect_equal(b2.length(), 3)?

	b3 := Bytes([10, 20, 30])
	expect_equal(b3.length(), 3)?
	void expect_fault(
		() => {
			_ := c4_set_move_then_panic(["a" + "1", "b" + "2"])
		}
	)?
	void expect_fault(
		() => {
			_ := c4_set_temp_clone_panic()
		}
	)?
}

test "C5 type-set field access runs Closeable closer on temporary base and borrows resource fields" {
	void expect_fault(
		() => {
			_ := peek_temp(() => Door("front" + "-door"))
		}
	)?

	r2 := peek_temp(() => Window("side" + "-win"))
	expect_true(r2.is_ok())?
	expect_equal(r2.get(), "side-win")?
	expect_equal(peek_inner_id(() => WrapA(InnerRes(42))), 42)?
	expect_equal(peek_inner_id(() => WrapB(InnerRes(99))), 99)?
}
