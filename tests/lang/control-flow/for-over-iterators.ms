// conform: tags=control-flow,iterators,tier-core
// conform: phase=run
import (
	BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
)

type Countdown {
	left Int
}

fn var Countdown.next() Int? {
	if self.left == 0 {
		return null
	}

	self.left -= 1
	return self.left + 1
}

type Failing {
	left Int
}

fn var Failing.next() Int?! {
	if self.left == 0 {
		return error(Error("stop", kind: "EINVAL"))
	}

	self.left -= 1
	return ok(self.left)
}

fn sum_failing() Int! {
	var total = 0
	for n in Failing(2) {
		total += n
	}
	return ok(total)
}

fn main() Void {
	var seen List[Int] = []
	for n in Countdown(3) {
		seen.append(n)
	}
	if seen != [3, 2, 1] { panic(f"countdown {seen}") }

	// A variable is advanced in place, so the loop leaves it where it stopped.
	var held = Countdown(5)
	for n in held {
		if n == 3 { break }
	}
	if held.left != 2 { panic(f"held {held.left}") }

	// An error from `next` leaves the function with that error.
	if not sum_failing().is_error() { panic("the error was lost") }

	// A set is visited member by member.
	var sum = 0
	var members Set[Int] = Set[Int]()
	members.add(4)
	members.add(5)
	members.add(6)
	for m in members {
		sum += m
	}
	if sum != 15 { panic(f"set {sum}") }

	// `drain` hands the bytes over and leaves the builder empty.
	var b = BytesBuilder()
	b.append_bytes("abc".to_bytes())

	first := b.drain()
	b.append_bytes("de".to_bytes())

	second := b.drain()
	if first.length() != 3 or second.length() != 2 { panic("drain") }
}
