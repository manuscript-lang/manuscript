// conform: tags=ownership,tier-core
// conform: phase=check
// Passing Shared[T] where &T, var &T, or T is expected is rejected by the type
// checker with hints pointing to .get() / .edit() / .take().
import Shared, shared from "@std/shared.ms"

type Config {
	port Int
	hosts List[String]
}

fn read_cfg(c &Config) Int => c.port

fn mutate_cfg(var c &Config) Void {
	c.port = 9000
}

fn consume_cfg(c Config) Int => c.port

fn pass_to_ref_param() Int {
	cfg := shared(Config(port: 8080, hosts: ["a"]))
	return read_cfg(cfg)
}

fn pass_to_var_param() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	mutate_cfg(cfg)
}

fn pass_to_move_param() Int {
	cfg := shared(Config(port: 8080, hosts: ["a"]))
	return consume_cfg(cfg)
}
