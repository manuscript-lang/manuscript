// conform: tags=ownership,tier-core
// conform: phase=check
// Calling a mutating/consuming method directly on Shared[T], or passing Shared[T] to a
// var or move T parameter, is rejected by the type checker with hints pointing to
// edit(...) / take(...).
import Shared, shared from "@std/shared.ms"

type Config {
	port Int
	hosts List[String]
}

fn var Config.bump() Void {
	self.port += 1
}

fn mutate_cfg(var c &Config) Void {
	c.port = 9000
}

fn consume_cfg(c Config) Int {
	return c.port
}

fn direct_var_method() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	cfg.bump()
}

fn direct_element_mutator_callback() Void {
	var xs = shared([Config(port: 8080, hosts: ["a"])])
	xs.for_each((var c) => { c.port += 1 })
}

fn pass_to_var_param() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	mutate_cfg(cfg)
}

fn pass_to_move_param() Int {
	cfg := shared(Config(port: 8080, hosts: ["a"]))
	return consume_cfg(cfg)
}

type Counter {
	n Int
}

fn var Counter.next() Int? {
	if self.n >= 3 { return null }

	self.n += 1
	return self.n
}

fn direct_for_mutating_iterator() Void {
	var it = shared(Counter(n: 0))
	for x in it {
		print(x)
	}
}
