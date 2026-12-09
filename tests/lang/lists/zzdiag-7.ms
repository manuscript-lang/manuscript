// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

D := {"one": 1, "two": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("a")
	var total = 0
	for i in 0..3 {
		total += D.get("two") or 0
	}
	say(f"{total}")
	return 0
}
