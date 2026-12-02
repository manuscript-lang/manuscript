// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.clock.read
import serve from "./serve.ms"

fn main() Int {
	return serve("dev")
}
