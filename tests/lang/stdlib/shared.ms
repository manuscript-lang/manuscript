// conform: tags=testing
// conform: phase=test
import (
	Placement, Promise, PromiseOptions, promise from "@std/concurrency/promise.ms",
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
// expect-exit: 0
// expect-tests: passed=5 failed=0
