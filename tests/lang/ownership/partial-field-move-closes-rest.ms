// conform: tags=tier-stdlib
// conform: phase=run
// A resource field moves out of a record the callee owns: the new owner closes it, and
// the record closes the other fields (last declared first), on every path. A
// destructured temporary closes the parts it does not bind. A record of plain resources
// (nothing to drop) closes its other fields the same way, whether a parameter or a
// local, and on each path only the fields that path did not hand on, also when a
// narrowed nullable of the record hands a field on.
import stdout from "@std/io/io.ms"

type Door {
	name String
}

fn move Door.close() Void! {
	stdout().write(f"close {self.name}\n").get()
}

type Room {
	first, second Door
}

type Gate {
	id Int
}

fn move Gate.close() Void! {
	stdout().write(f"close g{self.id}\n").get()
}

type Yard {
	front, back Gate
}

fn pick(move y Yard) Gate {
	return y.back
}

fn local() Gate {
	y := Yard(Gate(3), Gate(4))
	return y.front
}

fn swapped() Yard {
	y := Yard(Gate(5), Gate(6))
	return Yard(y.back, y.front)
}

fn keep_gate(move g Gate) Void {
	void g.id
}

fn maybe_back(flag Bool) Gate {
	y := Yard(Gate(7), Gate(8))
	if flag {
		keep_gate(y.back)
	}
	return y.front
}

fn narrowed() Gate {
	y Yard? := Yard(Gate(9), Gate(10))
	if y != null {
		return y.front
	}

	return Gate(0)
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
	room := Room(Door("t1"), Door("t2"))
	kept := room.first
	void kept.name
}

fn main() Void {
	_a := both(Room(Door("a1"), Door("a2")))
	_b := branch(Room(Door("b1"), Door("b2")), true)
	_c := branch(Room(Door("c1"), Door("c2")), false)
	temporary()

	_d := pick(Yard(Gate(1), Gate(2)))
	_e := local()
	_f := swapped()
	_g := maybe_back(true)
	_h := maybe_back(false)
	_i := narrowed()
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
// expect-stdout: close g8
// expect-stdout: close g8
// expect-stdout: close g10
// expect-stdout: close g9
// expect-stdout: close g7
// expect-stdout: close g7
// expect-stdout: close g5
// expect-stdout: close g6
// expect-stdout: close g3
// expect-stdout: close g2
// expect-stdout: close b1
// expect-stdout: close a2
