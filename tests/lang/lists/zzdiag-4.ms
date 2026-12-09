// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

D := {"one": 1, "two": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("a")
	var o = D
	say("b")
	o.add("c", 3)
	say(f"{o.length()}")
	return 0
}
