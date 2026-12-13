// conform: tags=ownership,tier-core
// conform: phase=check
// Ownership rejects mutating through a transparent Shared[T] field borrow: direct field
// assignment, mutating a field's collection, taking a `var` borrow of a field, and
// calling edit() while a transparent field borrow is still live.
import shared from "@std/shared.ms"

type Config {
	port Int
	hosts List[String]
	meta Map[String, String] = {}
}

fn hold Config.host_list() &List[String] => self.hosts

fn borrow_hosts(hold c &Config) &List[String] => c.hosts

fn direct_field_assign() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	cfg.port = 9000
}

fn direct_field_method_mutate() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	cfg.hosts.append("b")
}

fn direct_var_borrow() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	var hs = cfg.hosts
	hs.append("b")
}

fn direct_var_hold_method() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	var hs = cfg.host_list()
	hs.append("b")
}

fn direct_var_hold_fn() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	var hs = borrow_hosts(cfg)
	hs.append("b")
}

fn direct_if_var_probe() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"], meta: {"k": "v"}))
	if var v = cfg.meta["k"]? {
		v = "changed"
	}
}

fn edit_while_transparently_borrowed() UInt {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	hs := cfg.hosts
	cfg.edit().port = 9000
	return hs.length()
}
