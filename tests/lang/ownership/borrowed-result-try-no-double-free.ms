// conform: tags=ownership,testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	expect_equal, expect_ok, expect_true from "@std/test/test.ms",
)

enum Val {
	Null
	Text(s String)
	Blob(b Bytes)
}

fn hold Val.as_text() &String? => match self {
	Val.Text(s) => s
	_ => null
}

fn hold Val.as_blob() &Bytes? => match self {
	Val.Blob(b) => b
	_ => null
}

type Holder {
	vals List[Val]
}

fn require_val(hold h &Holder, idx UInt) &Val! {
	if idx >= h.vals.length() { return error(Error("out of range", kind: "ERANGE")) }
	return ok(h.vals[idx])
}

fn read_text(h &Holder, idx UInt) String! {
	v := require_val(h, idx)?
	s := v.as_text()
	if s == null { return error(Error("not text")) }

	return ok(s.clone())
}

fn read_blob(h &Holder, idx UInt) Bytes! {
	v := require_val(h, idx)?
	b := v.as_blob()
	if b == null { return error(Error("not blob")) }

	return ok(b.clone())
}

fn relay_val(hold outcome &Val!) &Val! {
	match outcome {
		ok(v) => { return ok(v) }
		error(e) => { return error(e) }
	}
}

fn unwrap_relayed(outcome &Val!) String! {
	v := relay_val(outcome).clone()?
	s := v.as_text()
	if s == null { return error(Error("not text")) }

	return ok(s.clone())
}

type Cause {
	code Int
	text String
}

fn pick_cause(hold causes &List[Cause], at UInt) &Cause! {
	if at >= causes.length() { return error(Error("oob", kind: "ERANGE")) }
	return ok(causes[at])
}

fn build_causes(tag Int) List[Cause] => [
	Cause(1, f"heap-cause-one-payload-longer-than-16-{tag}"),
	Cause(2, f"heap-cause-two-payload-longer-than-16-{tag}")
]

fn read_temp_cause(tag Int, at UInt) String! {
	c := pick_cause(build_causes(tag), at)?
	clobber := f"ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ-{tag}"
	return ok(f"{c.text}|{clobber}")
}

fn read_stored_temp_result(tag Int, at UInt) String! {
	res := pick_cause(build_causes(tag), at)
	clobber := f"QQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQ-{tag}"
	c := res?
	return ok(f"{c.text}|{clobber}")
}

fn read_branch_stored_temp_result(flag Bool, tag Int) String! {
	res := if flag {
		pick_cause(build_causes(tag), 0)
	} else {
		pick_cause(build_causes(tag), 1)
	}
	clobber := f"RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR-{tag}"
	c := res?
	return ok(f"{c.text}|{clobber}")
}

fn read_branch_temp(flag Bool, tag Int) String! {
	c := if flag {
		pick_cause(build_causes(tag), 0)?
	} else {
		pick_cause(build_causes(tag), 1)?
	}
	clobber := f"YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY-{tag}"
	return ok(f"{c.text}|{clobber}")
}

fn read_mixed_branch(h &Holder, flag Bool, tag Int) String! {
	v := if flag {
		require_val(h, 0)?
	} else {
		Val.Text(f"fresh-owned-branch-string-long-{tag}")
	}
	s := v.as_text()
	if s == null { return error(Error("not text")) }

	return ok(s.clone())
}

fn mutate_unwrapped(h &Holder) String! {
	var v = (require_val(h, 0)?).clone()
	first := (v.as_text() or "").clone()
	v = Val.Text(f"replaced-owned-string-long-enough-{99}")

	second := (v.as_text() or "").clone()
	return ok(f"{first}|{second}")
}

fn store_in_var_result(h &Holder) String! {
	var r Val! = require_val(h, 0).clone()
	first := (r.get().as_text() or "").clone()
	r = ok(Val.Text(f"overwritten-result-payload-long-{88}"))

	second := (r.get().as_text() or "").clone()
	return ok(f"{first}|{second}")
}

interface ValSource {
	hold fn get_val(idx UInt) &Val!
}

fn hold Holder.get_val(idx UInt) &Val! => require_val(self, idx)

fn read_via_iface(src &ValSource, idx UInt) String! {
	v := src.get_val(idx)?
	s := v.as_text()
	if s == null { return error(Error("not text")) }

	return ok(s.clone())
}

type TrackedRes {
	id Int
	label, log String
}

fn move TrackedRes.close() Void! {
	void append_file(self.log, f"{self.id},").wait()
}

fn logged(path &String) String {
	read := read_file(path).wait()
	if bytes := read { return bytes.decode_utf8() or "" }

	return ""
}

type ResPool {
	res TrackedRes
}

fn get_res(hold p &ResPool) &TrackedRes! {
	if p.res.id < 0 { return error(Error("bad")) }
	return ok(p.res)
}

fn forward_res(hold p &ResPool) &TrackedRes! => ok(get_res(p)?)

fn make_tracked_res(id Int, log &String) TrackedRes! => ok(
	TrackedRes(id: id, label: "owned", log: log.clone())
)

fn inspect_res(p &ResPool) Int! {
	r := forward_res(p)?
	direct := get_res(p)
	expect_true(direct.is_ok())?
	return ok(r.id)
}

test "unwrapping &Enum! with ? does not double-free heap String or Bytes payloads" {
	n := 42
	dyn := f"dynamic-heap-string-payload-longer-than-16-{n}"
	raw := Bytes(
		[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20]
	)
	h := Holder(vals: [Val.Text(dyn), Val.Blob(raw)])
	r1 := read_text(h, 0)?
	clobber := f"XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX-{n}"
	r2 := read_text(h, 0)?
	expect_equal(r1, "dynamic-heap-string-payload-longer-than-16-42")?
	expect_equal(r2, "dynamic-heap-string-payload-longer-than-16-42")?
	expect_equal(clobber, "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX-42")?

	b1 := read_blob(h, 1)?
	clobber_b := Bytes(
		[
			99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
			99
		]
	)
	b2 := read_blob(h, 1)?
	expect_equal(b1.length(), 20)?
	expect_equal(b2.length(), 20)?
	expect_equal(b2[0], 1)?
	expect_equal(clobber_b[0], 99)?
}

test "cloning and unwrapping relayed borrowed Result does not double-free Error" {
	n := 7
	failed Val! := error(
		Error(f"borrowed-heap-error-message-longer-than-16-{n}", kind: "ETEST")
	)
	r1 := unwrap_relayed(failed)
	clobber := f"WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW-{n}"
	r2 := unwrap_relayed(failed)
	expect_true(r1.is_error())?
	expect_true(r2.is_error())?
	expect_equal(r1.err().message, "borrowed-heap-error-message-longer-than-16-7")?
	expect_equal(r2.err().message, "borrowed-heap-error-message-longer-than-16-7")?
	expect_equal(failed.err().message, "borrowed-heap-error-message-longer-than-16-7")?
	expect_equal(clobber, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW-7")?
}

test "temporary hold args, mixed branches, var stores, and interface &T! calls" {
	expect_equal(
		read_temp_cause(3, 1)?,
		"heap-cause-two-payload-longer-than-16-3|ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ-3",
	)?
	expect_equal(
		read_stored_temp_result(3, 1)?,
		"heap-cause-two-payload-longer-than-16-3|QQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQ-3",
	)?
	expect_equal(
		read_branch_stored_temp_result(true, 6)?,
		"heap-cause-one-payload-longer-than-16-6|RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR-6",
	)?
	expect_equal(
		read_branch_stored_temp_result(false, 6)?,
		"heap-cause-two-payload-longer-than-16-6|RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR-6",
	)?
	expect_equal(
		read_branch_temp(true, 4)?,
		"heap-cause-one-payload-longer-than-16-4|YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY-4",
	)?
	expect_equal(
		read_branch_temp(false, 4)?,
		"heap-cause-two-payload-longer-than-16-4|YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY-4",
	)?

	h := Holder(vals: [Val.Text(f"original-holder-text-long-enough-{5}")])
	expect_equal(read_mixed_branch(h, true, 5)?, "original-holder-text-long-enough-5")?
	expect_equal(read_mixed_branch(h, false, 5)?, "fresh-owned-branch-string-long-5")?
	expect_equal(
		mutate_unwrapped(h)?,
		"original-holder-text-long-enough-5|replaced-owned-string-long-enough-99"
	)?
	expect_equal(
		store_in_var_result(h)?,
		"original-holder-text-long-enough-5|overwritten-result-payload-long-88"
	)?
	expect_equal(read_via_iface(h, 0)?, "original-holder-text-long-enough-5")?
	expect_equal(read_text(h, 0)?, "original-holder-text-long-enough-5")?
}

test "unwrapping &Closeable! with ? does not close borrowed resource" {
	tmp := expect_ok(temporary("ms-res-borrow-"))?
	log := f"{tmp.path()}/log"

	if true {
		p := ResPool(
			res: TrackedRes(
				id: 7, label: f"resource-label-longer-than-16-{7}", log: log.clone()
			)
		)
		expect_equal(inspect_res(p)?, 7)?
		expect_equal(logged(log), "")?
		expect_equal(p.res.label, "resource-label-longer-than-16-7")?

		owned := make_tracked_res(9, log)?
		expect_equal(owned.id, 9)?
	}

	expect_equal(logged(log), "9,7,")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
