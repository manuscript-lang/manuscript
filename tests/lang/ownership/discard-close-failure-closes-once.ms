// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	expect_contains, expect_equal, expect_fault from "@std/test/test.ms",
)

type Item {
	id Int
	log String
	fail Bool
}

fn move Item.close() Void! {
	append_file(self.log, f"{self.id},").wait()?
	if self.fail { return error(Error("close failed")) }
}

fn events(log &String) String! {
	bytes := read_file(log).wait()?
	return ok(bytes.decode_utf8() or "")
}

fn list_remove(log &String) Void {
	var items = [Item(1, log.clone(), true)]
	items.remove(0)
}

fn map_add(log String) Void {
	var m = Map[String, Item]()
	m.add("a", Item(1, log.clone(), true))
	m.add("a", Item(2, log, false))
}

fn map_remove(log &String) Void {
	var m = Map[String, Item]()
	m.add("a", Item(1, log.clone(), true))
	m.remove("a")
}

fn list_splice(log &String) Void {
	var items = [Item(1, log.clone(), true), Item(5, log.clone(), false)]
	items.splice(0, 1, [])
}

test "remove whose close fails closes the entry once" {
	temp := temporary("w1-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => list_remove(log.clone()))?
	expect_equal(events(log)?, "1,")?
}

test "map add over an entry whose close fails closes each once" {
	temp := temporary("w2-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => map_add(log.clone()))?
	expect_equal(events(log)?, "1,2,")?
}

test "map remove whose close fails closes the entry once" {
	temp := temporary("w3-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => map_remove(log.clone()))?
	expect_equal(events(log)?, "1,")?
}

test "splice over an entry whose close fails closes each once" {
	temp := temporary("w4-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => list_splice(log.clone()))?
	expect_equal(events(log)?, "1,5,")?
}

fn list_splice_multi(log String) Void {
	var items = [
		Item(1, log.clone(), false), Item(2, log.clone(), true),
		Item(3, log.clone(), false)
	]
	items.splice(0, 2, [Item(4, log, false)])
}

test "splice over multiple entries whose close fails closes each once" {
	temp := temporary("w6-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => list_splice_multi(log.clone()))?
	expect_equal(events(log)?, "2,1,3,4,")?
}

fn map_clear(log String) Void {
	var m = Map[String, Item]()
	m.add("a", Item(1, log.clone(), false))
	m.add("b", Item(2, log, true))
	m.clear()
}

test "map clear whose close fails closes each entry once" {
	temp := temporary("w7-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => map_clear(log.clone()))?
	expect_equal(events(log)?, "2,1,")?
}

fn list_clear(log String) Void {
	var items = [Item(1, log.clone(), false), Item(2, log, true)]
	items.clear()
}

test "list clear whose close fails closes each entry once" {
	temp := temporary("w8-")?
	log := f"{temp.path()}/log"
	void expect_fault(() => list_clear(log.clone()))?
	expect_equal(events(log)?, "2,1,")?
}

fn list_set(log String) Void {
	var items = [Item(1, log.clone(), true)]
	items.set(0, Item(2, log, false))
}

test "set over an entry whose close fails closes each once" {
	temp := temporary("w5-")?
	log := f"{temp.path()}/log"
	fault := expect_fault(() => list_set(log.clone()))?
	expect_contains(fault, "could not be closed")?
	expect_equal(events(log)?, "1,2,")?
}
// expect-exit: 0
// expect-tests: passed=8 failed=0
