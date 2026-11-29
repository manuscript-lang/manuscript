import (
	OpenMode, open from "@std/os/fs.ms",

	format_money from "./money.ms",
	parse_ledger, render_ledger from "./parse.ms",
	quote_batch from "./price.ms",
	Stay from "./stay.ms",
)

// The ledger owns the stays and the path it last normalized to disk.
export type Ledger {
	path String
	stays List[Stay]
}

export fn empty_ledger(path String) Ledger {
	return Ledger(path: path.clone(), stays: [])
}

export fn load_ledger(path, text String) Ledger! {
	stays := parse_ledger(text)?
	return ok(Ledger(path: path.clone(), stays: stays))
}

fn var Ledger.add(stay Stay) Void! {
	// quote rejects a stay the ledger should not store
	void quote_one(stay.clone())?
	self.stays.append(stay.clone())
	return ok()
}

fn quote_one(stay Stay) Int! {
	return quote_batch([stay.clone()])
}

fn Ledger.for_boat(boat String) List[Stay] {
	return self.stays.filter(stay => stay.boat == boat)
}

fn Ledger.count() Int {
	return self.stays.length()
}

fn Ledger.due() Int! {
	return quote_batch(self.stays)
}

fn Ledger.boats() List[String] {
	return self.stays.map(stay => stay.boat.clone()).distinct()
}

fn Ledger.render() String {
	return render_ledger(self.stays)
}

// Rewrites the ledger file as the normalized line format. The handle closes on every
// exit.
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
fn Ledger.snapshot() Void! {
	file := open(self.path, OpenMode.Write)?
	file.write(self.render())?
	return file.close()
}

export fn due_by_boat(ledger Ledger) List[String]! {
	var lines = List[String]()

	for boat in ledger.boats() {
		owed := quote_batch(ledger.for_boat(boat))?
		lines.append(f"{boat} {format_money(owed)}")
	}

	return ok(lines)
}

import (
	read_file from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",
)

test "adding a stay increases what is due" {
	var ledger = empty_ledger("unused.txt")
	stay := Stay(boat: "Ada", slip: "A1", nights: 1, rate_cents: 1000, note: "")
	ledger.add(stay)?
	expect_equal(ledger.count(), 1)?
	expect_equal(ledger.for_boat("Ada").length(), 1)?
	expect_equal(ledger.due()?, 1088)?
}

test "load skips comments" {
	ledger := load_ledger("dock.txt", "# n\nAda,A1,1,10.00\n")?
	expect_equal(ledger.count(), 1)?
	expect_equal(ledger.render(), "Ada,A1,1,10.00\n")?
}

// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
test "snapshot round-trips through a file" {
	path := "scratch-ledger.txt"
	var ledger = load_ledger(path, "Ada,A1,2,10.00\nBea,B1,1,12.50,note\n")?
	ledger.snapshot()?

	bytes := read_file(path).wait()?
	text := bytes.decode_utf8()
	if text == null {
		return error(Error("snapshot was not utf-8"))
	}

	again := load_ledger(path, text)?
	expect_equal(again.count(), 2)?
	expect_equal(again.due()?, ledger.due()?)?
}
