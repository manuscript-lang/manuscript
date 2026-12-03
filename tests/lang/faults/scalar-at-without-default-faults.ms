// conform: tags=faults,strings,tier-core
// conform: phase=run
// conform: origin=String.scalar_at without a default
import stdout from "@std/io/io.ms"

fn main() Void {
	text := "a\u{e9}"
	void stdout().write(f"{text.scalar_at(0)}\n")
	void stdout().write(f"{text.scalar_at(1)}\n")
	void stdout().write(f"{text.scalar_at(2)}\n")
}
// expect-exit: 134
// expect-stdout: 97
// expect-stdout: 233
// expect-stderr: String.scalar_at: offset 2 does not start a scalar of the 3 byte text; pass a default
// expect-stderr:   at scalar-at-without-default-faults.ms:10 in main
