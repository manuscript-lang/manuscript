// conform: tags=match,ownership,tier-core
// conform: phase=run
// Each payload name of an arm is a binding of its own: moving `s` leaves `xs` readable.
enum Ev {
	Named(s String, xs List[Int])
	Stop
}

type Box {
	s String
}

fn show(e &Ev) Void {
	match e {
		Ev.Named(s, xs) => {
			print(s)
			print(xs.length())
		}
		Ev.Stop => print("stop")
	}
}

fn main() Void {
	e := Ev.Named(f"n{1}", [1, 2])
	match e {
		Ev.Named(s, xs) => {
			b := Box(s: s)
			print(b.s)
			print(f"{xs.length()}")
		}
		Ev.Stop => print("stop")
	}
	show(Ev.Named(f"m{2}", [3]))
	show(Ev.Stop)
}
// expect-exit: 0
// expect-stdout: n1
// expect-stdout: 2
// expect-stdout: m2
// expect-stdout: 1
// expect-stdout: stop
