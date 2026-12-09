// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Promise, promise from "@std/concurrency/promise.ms",
	expect_equal from "@std/test/test.ms",
)

type Target {
	host String
	port UInt
}

fn length_of(address String) UInt! {
	return ok(address.length())
}

fn port_of(target Target) UInt! {
	return ok(target.port + target.host.length())
}

fn start(move address String) Promise[UInt] {
	return promise(() => length_of(address))
}

fn start_local() Promise[UInt] {
	text := "local"
	return promise(() => length_of(text))
}

fn start_target(move target Target) Promise[UInt] {
	return promise(() => port_of(target))
}

test "a returned promise owns the parameter it captures" {
	address := "localhost"
	p := start(address.clone())
	expect_equal(p.wait()?, 9)?
	expect_equal(address.length(), 9)?
}

test "a returned promise owns a local it captures" {
	p := start_local()
	expect_equal(p.wait()?, 5)?
}

test "a returned promise owns an aggregate it captures" {
	p := start_target(Target("host", 80))
	expect_equal(p.wait()?, 84)?
}

test "dropping an unwaited returned promise ends it" {
	_p := start("dropped")
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
