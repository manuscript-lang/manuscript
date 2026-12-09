// conform: tags=strings,numbers,tier-core
// conform: phase=run
// conform: origin=String.slice takes UInt bounds: clamped to the text, snapped to whole scalars
import stdout from "@std/io/io.ms"

fn main() Void {
	text := "aé🙂z"
	var n UInt = text.length()
	void stdout().write(
		f"[{text.slice(0, 7)}] [{text.slice(3, 1)}] [{text.slice(2, 7)}] [{text.slice(1, 12)}] [{text.slice(n, n)}] [{text.slice(0, 18446744073709551615)}]\n"
	)
}
