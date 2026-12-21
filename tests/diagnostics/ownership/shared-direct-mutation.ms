// conform: tags=ownership,tier-core
// conform: phase=check
// Ownership rejects mutating through a Shared[T].get() borrow: direct field
// assignment, mutating a field's collection, taking a `var` borrow of a field, and
// calling .edit() while a .get() borrow is still live.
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
	cfg.get().port = 9000
}

fn direct_field_method_mutate() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	cfg.get().hosts.append("b")
}

fn direct_var_borrow() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	var hs = cfg.get().hosts
	hs.append("b")
}

fn direct_var_hold_method() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	var hs = cfg.get().host_list()
	hs.append("b")
}

fn direct_var_hold_fn() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	var hs = borrow_hosts(cfg.get())
	hs.append("b")
}

fn direct_if_var_probe() Void {
	var cfg = shared(Config(port: 8080, hosts: ["a"], meta: {"k": "v"}))
	if var v = cfg.get().meta["k"]? {
		v = "changed"
	}
}

fn edit_while_borrowed() UInt {
	var cfg = shared(Config(port: 8080, hosts: ["a"]))
	hs := cfg.get().hosts
	cfg.edit().port = 9000
	return hs.length()
}

type Point {
	x, y Int
}

fn direct_plain_record_field_assign() Void {
	var p = shared(Point(x: 1, y: 2))
	p.get().x = 3
}

enum Boxed {
	Hold(hosts List[String])
}

fn direct_index_field_assign() Void {
	var xs = shared([Config(port: 80, hosts: ["a"])])
	xs.get()[0].port = 90
}

fn direct_index_method_mutate() Void {
	var xs = shared([Config(port: 80, hosts: ["a"])])
	xs.get()[0].hosts.append("b")
}

fn edit_during_for_loop() Void {
	var xs = shared(["a", "b"])
	for s in xs.get() {
		xs.edit().append(s.clone())
	}
}

fn direct_match_payload_mutate() Void {
	var b = shared(Boxed.Hold(hosts: ["a"]))

	match b.get() {
		Hold(h) => h.append("b")
	}
}
