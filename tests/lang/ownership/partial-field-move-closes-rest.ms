// conform: tags=tier-stdlib
// conform: phase=run
// A resource field moves out of a record the callee owns: the new owner closes it, and
// the record closes the other fields (last declared first), on every path. A
// destructured temporary closes the parts it does not bind. A record of plain resources
// (nothing to drop) closes its other fields the same way, whether a parameter or a local.
import stdout from "@std/io/io.ms"

type Door {
	name String
}

fn move Door.close() Void! {
	stdout().write(f"close {self.name}\n").get()
}

type Room {
	first Door
	second Door
}

type Gate {
	id Int
}

fn move Gate.close() Void! {
	stdout().write(f"close g{self.id}\n").get()
}

type Yard {
	front Gate
	back Gate
}

fn pick(move y Yard) Gate {
	return y.back
}

fn local() Gate {
	y := Yard(Gate(3), Gate(4))
	return y.front
}

fn both(move r Room) List[Door] {
	var xs List[Door] = []
	xs.append(r.second)
	return xs
}

fn branch(move r Room, flag Bool) List[Door] {
	var xs List[Door] = []
	if flag {
		xs.append(r.first)
	}
	return xs
}

fn temporary() Void {
	{first: kept} := Room(Door("t1"), Door("t2"))
	void kept.name
}

fn main() Void {
	_a := both(Room(Door("a1"), Door("a2")))
	_b := branch(Room(Door("b1"), Door("b2")), true)
	_c := branch(Room(Door("c1"), Door("c2")), false)
	temporary()
	_d := pick(Yard(Gate(1), Gate(2)))
	_e := local()
}
// expect-exit: 0
// expect-stdout: close a1
// expect-stdout: close b2
// expect-stdout: close c2
// expect-stdout: close c1
// expect-stdout: close t2
// expect-stdout: close t1
// expect-stdout: close g1
// expect-stdout: close g4
// expect-stdout: close g3
// expect-stdout: close g2
// expect-stdout: close b1
// expect-stdout: close a2
