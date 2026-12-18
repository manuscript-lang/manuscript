// conform: tags=testing,maps,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	append_file, read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_fault from "@std/test/test.ms",
)

type Key {
	id Int
	label, log String
}

fn Key.hash() Int {
	void append_file(self.log, "H;").wait().get()
	if self.id < 0 { panic("hash failed") }
	return 0
}

fn Key.equals(other &Key) Bool {
	void append_file(self.log, "E;").wait().get()
	return self.id == other.id
}

fn Key.clone() Key { return Key(self.id, self.label.clone(), self.log.clone()) }

type Item {
	text, log String
}

fn move Item.close() Void! {
	void append_file(self.log, f"D:{self.text};").wait().get()
}

fn trace(path &String) String {
	return read_file(path).wait().get().decode_utf8() or ""
}

fn reset(path &String) Void { void write_file(path, "", replace: true).wait().get() }

test "add changes only the resolved value and retains the original key" {
	tmp := temporary("map-slot-").get()
	log := f"{tmp.path()}/log"
	var m = Map[Key, Item]()
	m.add(Key(1, "original", log.clone()), Item("old", log.clone()))
	reset(log)
	m.add(Key(1, "equal", log.clone()), Item("new", log.clone()))
	expect_equal(trace(log), "H;E;D:old;")?
	expect_equal(m.keys()[0].label, "original")?
	expect_equal(m.values()[0].text, "new")?
	m.add(Key(2, "second", log.clone()), Item("second", log.clone()))
	expect_equal(m.length(), 2)?
	expect_equal(m.keys()[1].label, "second")?
}

test "merge replaces a resolved value after cloning and appends misses" {
	tmp := temporary("map-slot-").get()
	log := f"{tmp.path()}/log"
	var m = Map[Key, String]()
	m.add(Key(1, "original", log.clone()), "old")

	var other = Map[Key, String]()
	other.add(Key(1, "equal", log.clone()), "next")
	other.add(Key(2, "second", log.clone()), "second")
	reset(log)
	m.merge(other)
	expect_equal(trace(log), "E;E;")?
	expect_equal(m.keys()[0].label, "original")?
	expect_equal(m.keys()[1].label, "second")?
	expect_equal(m.values()[0], "next")?
	expect_equal(other.values()[0], "next")?
}

test "update calls once before replacement and leaves a faulting callback unchanged" {
	tmp := temporary("map-slot-").get()
	log := f"{tmp.path()}/log"
	var m = Map[Key, Item]()
	key := Key(1, "original", log.clone())
	m.add(key.clone(), Item("old", log.clone()))
	reset(log)

	m.update(
		key,
		Item("initial", log.clone()),
		old => {
			void append_file(log, f"F:{old.text};").wait().get()
			return Item("next", log.clone())
		}
	)

	expect_equal(trace(log), "H;E;F:old;D:old;D:initial;")?
	reset(log)
	void expect_fault(
		() => m.update(
			key,
			Item("unused", log.clone()),
			old => {
				void append_file(log, f"F:{old.text};").wait().get()
				panic("stop before store")
			}
		)
	)?
	expect_equal(m.values()[0].text, "next")?
	expect_equal(trace(log), "H;E;F:next;D:unused;")?
	reset(log)

	missing := Key(2, "missing", log.clone())

	m.update(
		missing,
		Item("initial", log.clone()),
		old => {
			void append_file(log, f"F:{old.text};").wait().get()
			return Item("inserted", log.clone())
		}
	)

	expect_equal(trace(log), "H;E;F:initial;D:initial;")?
	expect_equal(m.keys()[1].label, "missing")?
	expect_equal(m.values()[1].text, "inserted")?
	reset(log)
	void expect_fault(
		() => m.add(
			Key(-1, "rejected", log.clone()), Item("rejected", log.clone())
		)
	)?
	expect_equal(trace(log), "H;D:rejected;")?
	expect_equal(m.length(), 2)?
	expect_equal(m.values()[0].text, "next")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
