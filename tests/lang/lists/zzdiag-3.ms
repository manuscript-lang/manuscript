// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

D := {"one": 1, "two": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	var key = "on"
	key = key + "e"
	say("b")
	v := D.get(key) or -1
	say(f"{v}")
	return 0
}
