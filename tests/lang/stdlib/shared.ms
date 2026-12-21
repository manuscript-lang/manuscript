// conform: tags=testing
// conform: phase=test
import (
	Placement, Promise, PromiseOptions, promise from "@std/concurrency/promise.ms",
	parse, stringify from "@std/data/json.ms",
	Shared, shared from "@std/shared.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

type Config {
	port Int
	hosts List[String]
}

type Node {
	value Int
	next Shared[Node]?
}

fn add_host(var cfg &Shared[Config], host String) Void {
	var c = cfg.edit()
	c.hosts.append(host)
}

test "a clone is another owner of the same value" {
	cfg := shared(Config(port: 8080, hosts: ["a"]))
	expect_true(cfg.is_unique())?

	other := cfg.clone()
	expect_false(cfg.is_unique())?
	expect_equal(other.get().port, 8080)?
	expect_equal(other.get().hosts[0], "a")?
}

test "edit copies a value other owners see, and changes a unique one in place" {
	cfg := shared(Config(port: 8080, hosts: ["a"]))
	var mine = cfg.clone()
	add_host(mine, "b")
	expect_equal(cfg.get().hosts.length(), 1)?
	expect_equal(mine.get().hosts.length(), 2)?
	expect_true(mine.is_unique())?
	add_host(mine, "c")
	expect_equal(mine.get().hosts.length(), 3)?
}

test "any value can be shared, including a function" {
	add := shared(fn(x Int) Int => x + 1)
	again := add.clone()
	expect_equal(again.get()(41), 42)?
}

fn chain(length Int) Int {
	var head Shared[Node]? = null
	var i = 0

	while i < length {
		head = shared(Node(value: i, next: head))
		i += 1
	}

	h := head
	if h != null { return h.get().value }

	return -1
}

test "a long chain drops without deep recursion" {
	expect_equal(chain(1000000), 999999)?
}

fn read_many(cfg &Shared[Config], rounds Int) Shared[Config]! {
	var total = 0
	var i = 0

	while i < rounds {
		c := cfg.clone()
		total += c.get().port
		i += 1
	}

	return ok(shared(Config(port: total, hosts: cfg.get().hosts.clone())))
}

fn start(cfg Shared[Config]) Promise[Shared[Config]] {
	return promise(
		() => read_many(cfg, 10000),
		options: PromiseOptions(placement: Placement.Spread)
	)
}

test "owners on other threads clone and drop the same value" {
	cfg := shared(Config(port: 1, hosts: ["a", "b"]))
	var started List[Promise[Shared[Config]]] = []
	var k = 0

	while k < 4 {
		started.append(start(cfg.clone()))
		k += 1
	}

	var sum = 0

	for p in started {
		result := p.wait()?
		sum += result.get().port
		expect_equal(result.get().hosts.length(), 2)?
	}

	expect_equal(sum, 40000)?
	expect_true(cfg.is_unique())?
}

test "take moves out in place when unique and clones when shared" {
	only := shared(Config(port: 9000, hosts: ["x", "y"]))
	unwrapped := only.take()
	expect_equal(unwrapped.port, 9000)?
	expect_equal(unwrapped.hosts.length(), 2)?

	first := shared(Config(port: 7000, hosts: ["a"]))
	second := first.clone()
	copied := second.take()
	expect_equal(copied.port, 7000)?
	expect_true(first.is_unique())?
	expect_equal(first.get().hosts[0], "a")?
}

test "equals and hash work on Shared values" {
	a := shared(Config(port: 80, hosts: ["a"]))
	same := a.clone()
	equal_copy := shared(Config(port: 80, hosts: ["a"]))
	different := shared(Config(port: 443, hosts: ["a"]))
	expect_true(a == same)?
	expect_true(a == equal_copy)?
	expect_false(a == different)?

	nan_list := shared([0.0 / 0.0])
	nan_same := nan_list.clone()
	expect_false(nan_list == nan_same)?

	k1 := shared("alpha")
	k2 := shared("beta")
	var counts Map[Shared[String], Int] = {}
	counts[k1.clone()] = 1
	counts[k2.clone()] = 2
	expect_equal(counts.get(shared("alpha")), 1)?
	expect_equal(counts.get(k2), 2)?
}

interface Scorer {
	fn score(x Int) Int
}

type Adder {
	bias Int
}

fn Adder.score(x Int) Int => x + self.bias

test "non-Closeable interface values can be shared" {
	s Scorer := Adder(bias: 10)
	held := shared(s)
	again := held.clone()
	expect_equal(again.get().score(5), 15)?
}

fn start_unique_check(cfg Shared[Config]) Promise[Bool] {
	return promise(
		() => ok(cfg.is_unique()), options: PromiseOptions(placement: Placement.Spread)
	)
}

test "a sole owner moved to another thread is immediately unique" {
	cfg := shared(Config(port: 8080, hosts: ["a"]))
	p := start_unique_check(cfg)
	expect_true(p.wait()?)?
}

type Envelope {
	label String
	cfg Shared[Config]
}

test "Shared satisfies Data for JSON stringify and Stringable for text" {
	cfg := shared(Config(port: 8080, hosts: ["a", "b"]))
	expect_equal(stringify(cfg)?, "{\"port\":8080,\"hosts\":[\"a\",\"b\"]}")?

	env := Envelope(label: "prod", cfg: cfg.clone())
	expect_equal(
		stringify(env)?,
		"{\"label\":\"prod\",\"cfg\":{\"port\":8080,\"hosts\":[\"a\",\"b\"]}}"
	)?

	greeting := shared("hello")
	expect_equal(greeting.to_string(), "hello")?
	expect_equal(f"say {greeting}", "say hello")?
}

fn Config.host_count() UInt => self.hosts.length()

fn hold Config.first_host() &String => self.hosts[0]

fn describe_config(c &Config) String => f"{c.port}:{c.hosts.length()}"

fn borrow_first(hold c &Config) &String => c.hosts[0]

fn run_scorer(s &Scorer) Int => s.score(7)

test "get borrows for fields, read-only methods, and &T arguments" {
	cfg := shared(Config(port: 8080, hosts: ["alpha", "beta"]))
	expect_equal(cfg.get().port, 8080)?
	expect_equal(cfg.get().hosts[0], "alpha")?
	expect_equal(cfg.get().hosts.length(), 2)?
	expect_equal(cfg.get().host_count(), 2)?
	expect_equal(cfg.get().first_host(), "alpha")?
	expect_equal(describe_config(cfg.get()), "8080:2")?
	expect_equal(borrow_first(cfg.get()), "alpha")?

	// Temporaries drop cleanly after borrows.
	expect_equal(shared(Config(port: 9090, hosts: ["tmp"])).get().port, 9090)?
	expect_equal(shared(Config(port: 9090, hosts: ["tmp"])).get().first_host(), "tmp")?
	expect_equal(
		describe_config(shared(Config(port: 9090, hosts: ["tmp"])).get()), "9090:1"
	)?

	adder := shared(Adder(bias: 5))
	expect_equal(run_scorer(adder.get()), 12)?

	opt Shared[Config]? := cfg.clone()

	if opt != null {
		expect_equal(opt.get().port, 8080)?
		expect_equal(opt.get().first_host(), "alpha")?
	}
}

type Hook {
	run fn(Int) Int
}

type HostView {
	host &String
}

type ConfigView {
	cfg &Config
}

test "get works with for loops, callable fields, look records, and nested Shared" {
	cfg := shared(Config(port: 8080, hosts: ["a", "b", "c"]))
	var joined = ""
	for h in cfg.get().hosts {
		joined = f"{joined}{h}"
	}
	expect_equal(joined, "abc")?

	v := HostView(host: cfg.get().hosts[1])
	expect_equal(v.host, "b")?

	opt Shared[Config]? := cfg.clone()

	if opt != null {
		cv := ConfigView(cfg: opt.get())
		expect_equal(cv.cfg.port, 8080)?
		expect_equal(cv.cfg.hosts[2], "c")?
	}

	hook := shared(Hook(run: x => x * 2))
	expect_equal(hook.get().run(21), 42)?

	xs := shared(["x", "y"])
	expect_equal(xs.get().length(), 2)?

	nested := shared(shared(Config(port: 90, hosts: ["z"])))
	expect_equal(stringify(nested)?, "{\"port\":90,\"hosts\":[\"z\"]}")?
	expect_equal(nested.get().get().port, 90)?
}

type CustomOps {
	label String
}

fn hold CustomOps.get() &String => self.label

fn CustomOps.edit() String => f"edit:{self.label}"

fn CustomOps.take() String => f"take:{self.label}"

fn CustomOps.is_unique() Bool => false

test "Shared methods compose cleanly with inner Map.get and custom get/edit/take" {
	var m = shared({"a": 1, "b": 2})
	expect_equal(m.get().get("a"), 1)?
	expect_equal(m.get().get("missing"), null)?
	m.edit()["c"] = 3
	expect_equal(m.get().get("c"), 3)?

	c := shared(CustomOps(label: "ok"))
	expect_equal(c.get().get(), "ok")?
	expect_equal(c.get().edit(), "edit:ok")?
	expect_equal(c.get().take(), "take:ok")?
	expect_false(c.get().is_unique())?
	expect_true(c.is_unique())?
}

test "Shared parses from JSON and round-trips cleanly" {
	cfg := parse[Shared[Config]]("{\"port\":8080,\"hosts\":[\"a\",\"b\"]}")?
	expect_equal(cfg.get().port, 8080)?
	expect_equal(cfg.get().hosts.length(), 2)?
	expect_equal(stringify(cfg)?, "{\"port\":8080,\"hosts\":[\"a\",\"b\"]}")?

	env := parse[Envelope](
		"{\"label\":\"prod\",\"cfg\":{\"port\":9000,\"hosts\":[\"x\"]}}"
	)?
	expect_equal(env.label, "prod")?
	expect_equal(env.cfg.get().port, 9000)?
	expect_equal(env.cfg.get().hosts[0], "x")?

	bad := parse[Shared[Config]]("{\"port\":\"nope\",\"hosts\":[]}")
	expect_true(bad.is_error())?

	nested := parse[Shared[Shared[Config]]]("{\"port\":7,\"hosts\":[\"n\"]}")?
	expect_equal(nested.get().get().port, 7)?
}

type Grid {
	cell Int
}

test "inner field named cell is accessible via get without colliding with Shared's private representation" {
	g := shared(Grid(cell: 42))
	expect_equal(g.get().cell, 42)?
}

enum Expr {
	Lit(value Int)
	Add(left, right Shared[Expr])
}

fn eval_expr(e &Shared[Expr]) Int {
	return match e.get() {
		Lit(v) => v
		Add(l, r) => eval_expr(l) + eval_expr(r)
	}
}

test "Comparable orders and sorts Shared values" {
	a := shared("alpha")
	b := shared("beta")
	expect_true(a < b)?
	expect_false(b < a)?
	expect_true(a <= a.clone())?

	var xs List[Shared[String]] = [shared("cherry"), shared("apple"), shared("banana")]
	xs.sort()
	expect_equal(xs[0], shared("apple"))?
	expect_equal(xs[1], shared("banana"))?
	expect_equal(xs[2], shared("cherry"))?
}

test "indexing works via get on Shared List and Map" {
	xs := shared(["a", "b", "c"])
	expect_equal(xs.get()[0], "a")?
	expect_equal(xs.get()[2], "c")?
	expect_equal(shared(["x", "y"]).get()[1], "y")?

	m := shared({"one": 1, "two": 2})
	expect_equal(m.get()["one"], 1)?
	expect_equal(m.get()["two"], 2)?
}

test "for loops work via get on Shared List, Map, and Set" {
	xs := shared(["a", "b", "c"])
	var joined = ""
	for x in xs.get() {
		joined = f"{joined}{x}"
	}
	expect_equal(joined, "abc")?

	var tmp_joined = ""
	for x in shared(["p", "q"]).get() {
		tmp_joined = f"{tmp_joined}{x}"
	}
	expect_equal(tmp_joined, "pq")?

	m := shared({"a": 1, "b": 2})
	var sum = 0
	for entry in m.get() {
		sum += entry.value
	}
	expect_equal(sum, 3)?

	var raw Set[String] = Set()
	raw.add("x")
	raw.add("y")

	s := shared(raw)
	var count = 0
	for k in s.get() {
		if k.length() > 0 { count += 1 }
	}
	expect_equal(count, 2)?
}

test "Shared functions can be called via get" {
	add := shared(fn(x Int) Int => x + 1)
	again := add.clone()
	expect_equal(again.get()(41), 42)?
	expect_equal(shared(fn(x Int) Int => x * 2).get()(21), 42)?
}

test "match works via get on Shared enum DAGs" {
	leaf := shared(Expr.Lit(value: 10))
	tree := shared(Expr.Add(left: leaf.clone(), right: leaf))
	expect_equal(eval_expr(tree), 20)?
}
// expect-exit: 0
// expect-tests: passed=20 failed=0
