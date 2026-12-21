// conform: tags=ownership,tier-core
// conform: phase=check
// Taking a consuming (move) method value directly from Shared[T] is rejected at compile
// time with a diagnostic pointing to `take(...)`.
import shared from "@std/shared.ms"

type Config {
	port Int
}

fn move Config.consume_self() Int => self.port

fn main() Void {
	cfg := shared(Config(port: 8080))
	f := cfg.consume_self
	void f()
}
