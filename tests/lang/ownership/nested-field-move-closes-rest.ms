// conform: tags=scope-cleanup,records
// conform: phase=run
// A resource part of a field (`e.y.b`) leaves its record: the record closes everything
// else it holds, the field's other parts included, and the part closes once with its
// new owner, whether the field holds plain resources or the record also needs a drop.
import Closeable from "@std/core.ms"

type Door {
	id Int
}

fn move Door.close() Void! {
	print(f"close {self.id}")
}

type Yard {
	a Door
	b Door
}

type Estate {
	y Yard
	c Door
}

type Manor {
	y Yard
	c Door
	name String
}

fn plain() Door {
	e := Estate(Yard(Door(1), Door(2)), Door(3))
	return e.y.b
}

fn named() Door {
	e := Manor(Yard(Door(4), Door(5)), Door(6), "manor".repeat(4))
	return e.y.a
}

fn either(flag Bool) Door {
	e := Manor(Yard(Door(7), Door(8)), Door(9), "either".repeat(4))
	if flag {
		return e.y.b
	}
	return e.c
}

fn main() Void {
	_p := plain()
	_n := named()
	_t := either(true)
	_f := either(false)
	print("end")
}
// expect-exit: 0
// expect-stdout: close 3
// expect-stdout: close 1
// expect-stdout: close 6
// expect-stdout: close 5
// expect-stdout: close 9
// expect-stdout: close 7
// expect-stdout: close 8
// expect-stdout: close 7
// expect-stdout: end
// expect-stdout: close 9
// expect-stdout: close 8
// expect-stdout: close 4
// expect-stdout: close 2
