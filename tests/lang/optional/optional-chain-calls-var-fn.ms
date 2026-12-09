// conform: tags=optional,mutation,tier-io
// conform: phase=run
// conform: origin=thread/type-checker-bug-bash
import stdout from "@std/io/io.ms"

type C {
	n UInt
	log List[String]
}

fn var C.bump() UInt {
	self.n += 1
	return self.n
}

fn var C.note(move s String) Void {
	self.log.append(s)
}

fn C.get() UInt => self.n

type H {
	c C?
}

fn show(x UInt?) Void {
	v := x

	if v != null {
		stdout().write(f"some {v}\n").get()
	} else {
		stdout().write("none\n").get()
	}
}

fn tick(var c C?) UInt? {
	return c?.bump()
}

fn leave_when_absent(var c C?) Void {
	c?.note("kept")
	stdout().write("present\n").get()
}

fn main() Void {
	var c C? = C(1, List[String]())
	var none_c C? = null
	show(c?.bump())
	show(c?.bump())
	c?.note("hi")
	show(c?.get())
	show(c?.log.length())

	var h = H(C(10, List[String]()))
	show(h.c?.bump())
	show(h.c?.get())
	show(tick(c))
	show(c?.get())

	var hn = H(null)
	show(tick(none_c))
	show(tick(hn.c))
	leave_when_absent(c)
	leave_when_absent(none_c)
	stdout().write("done\n").get()
}
// expect-exit: 0
// expect-stdout: some 2
// expect-stdout: some 3
// expect-stdout: some 3
// expect-stdout: some 1
// expect-stdout: some 11
// expect-stdout: some 11
// expect-stdout: some 4
// expect-stdout: some 4
// expect-stdout: none
// expect-stdout: none
// expect-stdout: present
// expect-stdout: done
