// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

type Door {
	id Int
	log String
}

fn move Door.close() Void! {
	void append_file(self.log, f"{self.id},").wait()
}

fn logged(path &String) String {
	read := read_file(path).wait()
	if bytes := read { return bytes.decode_utf8() or "" }

	return ""
}

fn open(id Int, log &String) Door? {
	return Door(id, log.clone())
}

fn early(log &String) Int {
	match open(1, log.clone()) {
		d => {
			if d.id == 1 { return 10 }
			return 20
		}
		null => {
			return 0
		}
	}
}

fn late(log &String) Int {
	n := match open(2, log.clone()) {
		d => d.id
		null => 0
	}

	return n
}

fn hand_on(log &String) Door? {
	match open(3, log.clone()) {
		d => return d
		null => return null
	}
}

test "a payload moved out of the arm is not closed by the match" {
	tmp := expect_ok(temporary("ms-log-"))?
	log := f"{tmp.path()}/log"
	kept := hand_on(log.clone())
	expect_equal(logged(log.clone()), "")?
	if kept != null {
		expect_equal(logged(log.clone()), "")?
	}
}

test "return from an arm closes the temporary scrutinee once" {
	tmp := expect_ok(temporary("ms-log-"))?
	log := f"{tmp.path()}/log"
	expect_equal(early(log.clone()), 10)?
	expect_equal(logged(log.clone()), "1,")?
}

test "falling out of the match closes it once" {
	tmp := expect_ok(temporary("ms-log-"))?
	log := f"{tmp.path()}/log"
	expect_equal(late(log.clone()), 2)?
	expect_equal(logged(log.clone()), "2,")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
