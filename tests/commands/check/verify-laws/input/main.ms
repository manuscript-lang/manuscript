import (
	parse from "@std/data/json.ms",
	require from "@std/test/verify.ms",
)

type Slot {
	i Int
}

fn Slot.invariant() Bool {
	return self.i >= 0 and self.i < 3
}

fn new_slot(i Int) Slot {
	require(i >= 0 and i < 3)
	return Slot(i: i)
}

fn var Slot.bump() Int {
	xs := [10, 20, 30]
	v := xs[self.i]
	self.i = (self.i + 1) % 3
	return v
}

type Holder {
	slot Slot
	items List[Int]
}

fn Holder.invariant() Bool {
	return self.items.length() <= 3
}

fn var Holder.advance() Int {
	return self.slot.bump()
}

fn var Holder.wreck() Void {
	self.slot.i = 7
}

fn reset(var s Slot) Void {
	s.i = 7
}

fn stuff(var h Holder) Void {
	h.items.append(1)
}

fn decode() Slot! {
	return parse[Slot]("{\"i\": 7}")
}

fn main() Void {
	var s = Slot(i: 7)
	reset(s)

	var h = Holder(slot: new_slot(1), items: [])
	stuff(h)
	void h.advance()
	void decode()
}
