// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

D := {"one": 1, "two": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("len " + D.length().to_string())
	say("built")
	return 0
}
