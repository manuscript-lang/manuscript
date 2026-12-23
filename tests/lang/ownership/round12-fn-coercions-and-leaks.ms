// conform: tags=ownership,tier-io
// conform: phase=test
// Regression tests for Round 12 compiler fn coercions, view-Result, and leak fixes:
// 1. fn(&T = def) and fn(&T?) coerced to fn(var &T) / fn(var &T?) do not read OOB
// 2. Indirect MK_FN returning &String and &Resource honors ret_borrowed without double-free/double-close
// 3. Mid-function failing close() drops live non-slot SSA locals
// 4. Adapted fn(Array[Resource, N]) and fn(Resource?) close their resources
// 5. Failing scope-exit closer closes discarded ok(Resource) return value
// 6. Panicking default drops earlier non-resource constructor fields and moved call args
// 7. Borrowed list/map literals drop temporary elements
// 8. view-Result (&T!) returns borrow ok without leaking clones and .get() does not double-free
import (
	promise from "@std/concurrency/promise.ms",
	Closeable, panic from "@std/core.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	compile from "@std/regex.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
)

fn events(log &String) String {
	if bytes := read_file(log).wait() { return bytes.decode_utf8() or "" }
	return ""
}

// --- 1. fn(&T = def) and fn(&T?) coerced to fn(var &T) / fn(var &T?) ---
fn read_int_def(x Int = 99) Int {
	return x + 1
}

fn read_str_def(s &String = "fallback") Int {
	return s.length().to_int() or 0
}

fn read_opt_int(x Int?) Int {
	return match x {
		null => -1
		v => v * 2
	}
}

fn call_var_int(f fn(var &Int) Int) Int {
	var v = 41
	return f(v)
}

fn call_var_str(f fn(var &String) Int) Int {
	var s = "hello-".concat("world")
	return f(s)
}

fn call_var_opt(f fn(var &Int?) Int) Int {
	var a Int? = 21
	var b Int? = null
	return f(a) + f(b)
}

test "fn with default param coerced to var param does not read OOB" {
	expect_equal(call_var_int(read_int_def), 42)?
	expect_equal(call_var_str(read_str_def), 11)?
	expect_equal(call_var_opt(read_opt_int), 41)?
}

// --- 2. Indirect MK_FN returning &String and &Resource ---
// Borrowed `&String` field so `mir_needs_drop(CountToken)` is false, exercising
// the `ms_check_holds_resource` check in `lower_function`.
type CountToken {
	id Int
	log &String
}

fn move CountToken.close() Void! {
	append_file(self.log, f"c{self.id};").wait()?
	return ok()
}

fn pick_str(hold s &String) &String {
	return s
}

fn pick_tok(hold t &CountToken) &CountToken {
	return t
}

fn make_owned_str() String {
	return "dyn-".concat("owned-str")
}

test "indirect fn returning borrowed String handles local, temp, and var" {
	f fn(hold &String) &String := pick_str
	s := make_owned_str()
	b := f(s)
	expect_equal(b, "dyn-owned-str")?

	from_temp := f(make_owned_str())
	expect_equal(from_temp, "dyn-owned-str")?

	var copied = f(s).clone()
	copied = copied.concat("!")
	expect_equal(copied, "dyn-owned-str!")?
	expect_equal(s, "dyn-owned-str")?
}

test "indirect fn returning borrowed resource does not double close" {
	dir := temporary(prefix: "r12-tok-")?
	log := f"{dir.path()}/events.log"
	f fn(hold &CountToken) &CountToken := pick_tok

	if true {
		t := CountToken(id: 7, log: log)
		v := f(t)
		expect_equal(v.id, 7)?
	}

	expect_equal(events(log), "c7;")?
}

// --- 3. Mid-function failing close drops live non-slot SSA locals ---
type FailClose {
	id Int
}

fn move FailClose.close() Void! {
	return error(Error(f"close-fail-{self.id}", kind: "ECLOSE"))
}

fn mid_fn_close_with_ssa() Int! {
	keep := "ssa-".repeat(12)
	nums := [1, 2, 3, 4]
	if true {
		_fc := FailClose(id: 1)
	}
	return ok((keep.length().to_int() or 0) + (nums.length().to_int() or 0))
}

test "mid-function failing close drops live non-slot SSA locals" {
	err := expect_error(mid_fn_close_with_ssa())?
	expect_equal(err.kind, "ECLOSE")?
}

// --- 4. Adapted fn(Array[Resource, N]) and fn(Resource?) close resources ---
type TrackedRes {
	id Int
	tag, log String
}

fn move TrackedRes.close() Void! {
	append_file(self.log, f"r{self.id};").wait()?
	return ok()
}

fn borrow_arr(a &Array[TrackedRes, 2]) Int {
	return a[0].id + a[1].id
}

fn borrow_opt(o &TrackedRes?) Int {
	return match o {
		null => 0
		r => r.id
	}
}

test "moved Array[Resource, N] and Resource? released by adapted fn" {
	dir := temporary(prefix: "r12-arr-")?
	log := f"{dir.path()}/events.log"
	fa fn(Array[TrackedRes, 2]) Int := borrow_arr
	arr Array[TrackedRes, 2] := [
		TrackedRes(id: 10, tag: "a".repeat(16), log: log.clone()),
		TrackedRes(id: 20, tag: "b".repeat(16), log: log.clone())
	]
	expect_equal(fa(arr), 30)?
	expect_equal(events(log), "r20;r10;")?

	fo fn(TrackedRes?) Int := borrow_opt
	opt TrackedRes? := TrackedRes(id: 42, tag: "o".repeat(16), log: log.clone())
	expect_equal(fo(opt), 42)?
	expect_equal(events(log), "r20;r10;r42;")?
}

// --- 5. Failing scope-exit closer closes discarded ok(Resource) ---
fn return_ok_resource_when_close_fails(log &String) TrackedRes! {
	_bad := FailClose(id: 9)
	good := TrackedRes(id: 5, tag: "good".repeat(10), log: log.clone())
	return ok(good)
}

test "failing scope-exit closer closes discarded ok(Resource)" {
	dir := temporary(prefix: "r12-ret-")?
	log := f"{dir.path()}/events.log"
	err := expect_error(return_ok_resource_when_close_fails(log))?
	expect_equal(err.kind, "ECLOSE")?
	expect_equal(events(log), "r5;")?
}

// --- 6. Panicking default drops earlier non-resource fields and moved args ---
fn boom_default() Int {
	panic("default-boom")
}

type WithOwnedDefault {
	items List[String]
	res TrackedRes
	val Int = boom_default()
}

fn take_and_default(s String, x Int = boom_default()) Int {
	return (s.length().to_int() or 0) + x
}

test "panicking default drops earlier owned fields and moved call args" {
	dir := temporary(prefix: "r12-def-")?
	log := f"{dir.path()}/events.log"
	r1 := promise(
		() => {
			_ := WithOwnedDefault(
				items: ["a".repeat(16), "b".repeat(16)],
				res: TrackedRes(id: 1, tag: "r".repeat(16), log: log.clone())
			)
			return ok(0)
		}
	).wait()
	_ := expect_error(r1)?
	expect_equal(events(log), "r1;")?

	r2 := promise(
		() => {
			_ := take_and_default("moved-".repeat(12))
			return ok(0)
		}
	).wait()
	_ := expect_error(r2)?
}

// --- 7. Borrowed list/map literals drop temporary elements ---
fn sum_ref_lists(xs &List[&List[Int]]) Int {
	var total = 0
	for item in xs {
		total += item.length().to_int() or 0
	}
	return total
}

fn sum_ref_map(m &Map[String, &List[Int]]) Int {
	var total = 0
	for v in m.values() {
		total += v.length().to_int() or 0
	}
	return total
}

test "list and map literals with borrowed temporary elements do not leak" {
	expect_equal(sum_ref_lists([[1, 2], [3, 4, 5]]), 5)?
	expect_equal(sum_ref_map({"a": [1, 2], "b": [3, 4, 5]}), 5)?
}

// --- 8. view-Result (&T!) borrows without leaking clones and .get() does not double-free ---
fn pass_view_result[T](hold r &T!) &T! {
	match r {
		ok(v) => { return ok(v) }
		error(e) => { return error(e) }
	}
}

test "view-Result ok return does not leak and .get() does not double-free" {
	orig List[String]! := ok(["alpha".repeat(8), "beta".repeat(8)])
	v := pass_view_result(orig)
	expect_equal(v.get().length(), 2)?

	compiled := compile(pattern: "[0-9]+")
	compiled_view := pass_view_result(compiled)
	pat := compiled_view.get()
	expect_true(pat.matches(text: "x123y"))?

	// Owned tag-1 error inside a 3-case view-Result (&List[Int]!)
	nums := [1, 2, 3]
	bad_slice := nums.slice(1, 10)
	slice_err := bad_slice.err()
	expect_true(slice_err.message.starts_with("value out of range: slice(1, 10)"))?

	// Borrowed tag-2 error forwarded through a 3-case view-Result (&List[String]!)
	orig_err List[String]! := error(Error(kind: "E_VIEW", message: "borrowed-view-error".repeat(2)))
	err_view := pass_view_result(orig_err)
	got_err := err_view.err()
	expect_equal(got_err.kind, "E_VIEW")?
	expect_equal(got_err.message, "borrowed-view-error".repeat(2))?
}
// expect-exit: 0
// expect-tests: passed=9 failed=0
