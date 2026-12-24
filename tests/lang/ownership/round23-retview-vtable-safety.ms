// conform: tags=ownership,interfaces,tier-core
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_fault, expect_true from "@std/test/test.ms",
)

interface Animal {
	fn speak() String
}

type Dog {
	name String
}

fn Dog.speak() String => self.name.clone()

interface Shelf {
	hold fn best() &Animal
	hold fn maybe_best() &Animal?
}

type Kennel {
	dog Dog
}

fn hold Kennel.best() &Animal => self.dog

fn hold Kennel.maybe_best() &Animal? => self.dog

fn pick_best(hold k &Kennel) &Animal => k.best()

fn pass_best(hold k &Kennel) &Animal => k.best()

fn take_animal(a Animal) String => a.speak()

interface Peer {
	hold fn pick(tag String) &Self
	fn label() String
}

type Node {
	name String
}

fn hold Node.pick(tag String) &Node {
	return match tag.is_empty() {
		true => self
		false => self
	}
}

fn Node.label() String => self.name.clone()

type Bomb {
	msg String
	arm Bool
}

fn Bomb.clone() Bomb {
	if self.arm { panic("clone boom: " + self.msg) }
	return Bomb(self.msg.clone(), self.arm)
}

interface BombSelf {
	fn get_self() Self
	fn get_self_direct(hold other &Self) Self
	fn get_opt() Bomb?
}

fn Bomb.get_self() &Bomb => self

fn Bomb.get_self_direct(hold other &Bomb) &Bomb {
	return other
}

fn Bomb.get_opt() &Bomb? => self

type Cursor {
	items &List[String]
	at UInt
}

fn var Cursor.next() &String? {
	if self.at >= self.items.length() { return null }

	self.at += 1
	return self.items[self.at - 1]
}

test "C1 direct and interface ret_view on temporaries and moves" {
	a := Kennel(Dog("rex" + "!")).best()
	expect_equal(a.speak(), "rex!")?

	m := Kennel(Dog("milo" + "!")).maybe_best()
	expect_true(m != null)?
	if m != null { expect_equal(m.speak(), "milo!")? }

	s := pick_best(Kennel(Dog("spot" + "!")))
	expect_equal(s.speak(), "spot!")?

	k := Kennel(Dog("luna" + "!"))
	expect_equal(pass_best(k).speak(), "luna!")?
	expect_equal(take_animal(k.best()), "luna!")?

	xs := [k.best()]
	expect_equal(xs[0].speak(), "luna!")?

	fn via_shelf(sh &Shelf) String {
		v := sh.best()
		return v.speak()
	}

	expect_equal(via_shelf(Kennel(Dog("nova" + "!"))), "nova!")?

	var sh Shelf = Kennel(Dog("echo" + "!"))
	expect_equal(sh.best().speak(), "echo!")?

	sm := sh.maybe_best()
	expect_true(sm != null)?
	if sm != null { expect_equal(sm.speak(), "echo!")? }

	fn make_shelf() Shelf => Kennel(Dog("temp" + "!"))
	t1 := make_shelf().best()
	expect_equal(t1.speak(), "temp!")?

	t2 := make_shelf().maybe_best()
	expect_true(t2 != null)?
	if t2 != null { expect_equal(t2.speak(), "temp!")? }
}

test "C2 fn values and bound methods clone ret_view results" {
	f := pick_best
	a := f(Kennel(Dog("fido" + "!")))
	expect_equal(a.speak(), "fido!")?

	k := Kennel(Dog("bolt" + "!"))
	bm := k.best
	b := bm()
	expect_equal(b.speak(), "bolt!")?

	tm := Kennel(Dog("zoe" + "!")).best
	z := tm()
	expect_equal(z.speak(), "zoe!")?

	var sh Shelf = Kennel(Dog("kai" + "!"))
	im := sh.best
	i := im()
	expect_equal(i.speak(), "kai!")?
}

test "C3 vtable method_thunk owns non-borrowed Self return under ret_view" {
	var p Peer = Node("n" + "1")
	picked := p.pick("t" + "2")
	expect_equal(picked.label(), "n1")?
}

test "C4 vtable method_thunk checks unwind after custom clone before boxing" {
	void expect_fault(
		() => {
			var b BombSelf = Bomb("armed" + "!", true)
			_ := b.get_self()
		}
	)?

	void expect_fault(
		() => {
			var b BombSelf = Bomb("base" + "!", false)
			var other BombSelf = Bomb("armed" + "!", true)
			_ := b.get_self_direct(other)
		}
	)?

	void expect_fault(
		() => {
			var b BombSelf = Bomb("armed" + "!", true)
			_ := b.get_opt()
		}
	)?
}

test "C6 pure look record cursor still advances while previous borrow is live" {
	names := ["alpha" + "1", "beta" + "2"]
	var c = Cursor(names, 0)
	first := c.next()
	second := c.next()
	expect_true(first != null)?
	expect_true(second != null)?
	if first != null { expect_equal(first, "alpha1")? }
	if second != null { expect_equal(second, "beta2")? }
}

type DoorRes {
	tag String
}

fn move DoorRes.close() Void! => ok()

fn consume_door_res(d DoorRes) UInt => d.tag.length()

fn make_ok_text() String! => ok("hello" + " world")

fn make_err_text() String! => error(Error("boom" + "!", kind: "EIO"))

fn make_ok_door() DoorRes! => ok(DoorRes("oak" + "-door"))

test "C5 dying Result does not move out while another borrow of it is live" {
	r := make_ok_text()
	v := r.get().view(0, 5)

	if true {
		x := r.get()
		expect_equal(x, "hello world")?
	}

	expect_equal(v, "hello")?

	er := make_err_text()
	e := er.err().message.view(0, 4)
	var out = Error("init")
	out = er.err().clone()
	expect_equal(out.message, "boom!")?
	expect_equal(e, "boom")?

	er2 := make_err_text()
	summary := f"{er2.err().kind}:{er2.err().message}"
	expect_equal(summary, "some(EIO):boom!")?

	dr := make_ok_door()

	if dr.is_ok() {
		d := dr.get()
		expect_equal(consume_door_res(d), 8)?
	}
}
