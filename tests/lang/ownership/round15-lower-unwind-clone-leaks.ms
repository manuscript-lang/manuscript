// conform: tags=ownership,tier-core
// conform: phase=test
// Regression tests for:
// 1. Immutable for-loop / probe aliases in `fn hold` returning `&T?` must not clone and leak.
// 2. Moved-receiver `.get()` on a dying `Result` must take & release without leaking.
// 3. Partial-move unwind on records/enums with borrowed fields must not drop borrowed fields.
// 4. Cloning and constructor-default unwinding of borrowed interface fields (`&Iface`) must
//    allocate and free independent `MIR_IFACE_TAG_BOX` copies without double-free or leak.
// 5. Interface thunks adapting `fn hold () (&T)!` to `fn () T!` must release boxed `Result`
//    shells and clone tag-2 borrowed errors safely.
// 6. Custom `.clone()` on enums must be invoked through `MOP_Clone` (lists, optionals, generics).
import (
	Bytes from "@std/bytes.ms",
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

type HeaderField {
	name String
	value String
}

type HeaderBag {
	fields List[HeaderField]
	by_key Map[String, String]
}

fn hold HeaderBag.find(want &String) &String? {
	needle := want.clone()

	for field in self.fields {
		if field.name == needle {
			return field.value
		}
	}

	return null
}

fn hold HeaderBag.find_map(want &String) &String? {
	needle := want.clone()

	for entry in self.by_key {
		if entry.key == needle {
			return entry.value
		}
	}

	return null
}

test "hold for-loop alias returns view without leaking" {
	bag := HeaderBag(
		fields: [HeaderField("content-type", "text/plain" + "; charset=utf-8")],
		by_key: {"accept": "application/json" + "; q=1"},
	)

	for iter in 0..20 {
		void iter
		v := bag.find("content-type")
		expect_equal(v or "", "text/plain; charset=utf-8")?
		m := bag.find_map("accept")
		expect_equal(m or "", "application/json; q=1")?
	}
}

type SliceState {
	unread Bytes?
}

fn take_tail(var st &SliceState, src &Bytes) Void {
	if src.length() > 2 {
		st.unread = src.slice(2, src.length()).get()
	}
}

test "moved Result.get into optional field does not leak" {
	var st = SliceState(unread: null)
	payload := "hello-world-payload".to_bytes()

	for iter in 0..20 {
		void iter
		take_tail(st, payload)
		u := st.unread
		expect_true(u != null)?

		if u != null {
			expect_equal(u, "llo-world-payload".to_bytes())?
		}
	}
}

type StrView {
	view &String
}

type MixedLook {
	owned String
	view &String
}

enum MixedEnum {
	Both(owned String, view StrView)
	Empty
}

fn take_str(s String) String {
	return s
}

fn boom_str() String {
	panic("boom")
}

test "partial-move unwind skips borrowed fields on records and enums" {
	backing := "borrowed-" + "backing-string"
	p1 := promise(fn() String! {
		m := MixedLook(owned: "owned-" + "part", view: backing)
		t := take_str(m.owned)
		void t
		return ok(boom_str())
	})
	expect_true(p1.wait().is_error())?
	expect_equal(backing, "borrowed-backing-string")?

	p2 := promise(fn() String! {
		e := MixedEnum.Both(owned: "enum-" + "owned", view: StrView(backing))

		match e {
			MixedEnum.Both(owned, v) => {
				void v
				t := take_str(owned)
				void t
				return ok(boom_str())
			}
			MixedEnum.Empty => return ok("empty")
		}
	})
	expect_true(p2.wait().is_error())?
	expect_equal(backing, "borrowed-backing-string")?
}

interface Greeter {
	fn greet() String
}

type LoudGreeter {
	prefix String
}

fn LoudGreeter.greet() String {
	return self.prefix + "!"
}

type IfaceHolder {
	g &Greeter
	tag String
}

enum IfaceChoice {
	Named(h IfaceHolder, tag String)
	None
}

type IfaceDefaultPanic {
	g &Greeter
	after String = boom_str()
}

fn consume_holder(h IfaceHolder) String {
	return h.g.greet() + ":" + h.tag
}

fn consume_choice(c IfaceChoice) String {
	match c {
		IfaceChoice.Named(h, tag) => return h.g.greet() + ":" + h.tag + ":" + tag
		IfaceChoice.None => return "none"
	}
}

test "clone and default unwind of borrowed interface fields" {
	greeter := LoudGreeter("hello-" + "iface")
	holders := [IfaceHolder(g: greeter, tag: "v1-" + "tag")]
	h0 := holders[0]
	expect_equal(consume_holder(h0), "hello-iface!:v1-tag")?
	expect_equal(holders[0].g.greet(), "hello-iface!")?

	choices := [IfaceChoice.Named(h: IfaceHolder(g: greeter, tag: "inner-" + "tag"), tag: "enum-" + "tag")]
	c0 := choices[0]
	expect_equal(consume_choice(c0), "hello-iface!:inner-tag:enum-tag")?
	expect_equal(consume_choice(choices[0]), "hello-iface!:inner-tag:enum-tag")?

	p := promise(fn() String! {
		bad := IfaceDefaultPanic(g: greeter)
		return ok(bad.after)
	})
	expect_true(p.wait().is_error())?
	expect_equal(greeter.greet(), "hello-iface!")?
}

interface Finder {
	fn find(mode Int) String!
}

type BoxedFinder {
	val String
	stored_err Error
}

fn hold BoxedFinder.find(mode Int) (&String)! {
	if mode == 0 {
		return ok(self.val)
	}

	if mode == 1 {
		return error(self.stored_err)
	}

	return error(Error("fresh-" + "error"))
}

fn call_finder(f &Finder, mode Int) String! {
	return f.find(mode)
}

test "interface thunk adapting hold Result handles ok, borrowed error, and owned error" {
	bf := BoxedFinder(val: "found-" + "value", stored_err: Error("stored-" + "err"))

	for iter in 0..10 {
		void iter
		r0 := call_finder(bf, 0)
		expect_equal(r0.get(), "found-value")?

		r1 := call_finder(bf, 1)
		expect_true(r1.is_error())?
		expect_equal(r1.err().message, "stored-err")?

		r2 := call_finder(bf, 2)
		expect_true(r2.is_error())?
		expect_equal(r2.err().message, "fresh-error")?
	}

	expect_equal(bf.val, "found-value")?
	expect_equal(bf.stored_err.message, "stored-err")?
}

enum CustomCloneEnum {
	Val(gen Int, label String)
	Empty
}

fn CustomCloneEnum.clone() CustomCloneEnum {
	match self {
		CustomCloneEnum.Val(gen, label) => return CustomCloneEnum.Val(gen + 1, label + "+")
		CustomCloneEnum.Empty => return CustomCloneEnum.Empty
	}
}

fn dup_clonable[T Clonable](x &T) T {
	return x.clone()
}

type WrapEnum {
	item CustomCloneEnum
}

fn make_opt_enum(e CustomCloneEnum) CustomCloneEnum? {
	return e
}

test "custom enum clone hook runs through MOP_Clone" {
	xs := [CustomCloneEnum.Val(1, "a"), CustomCloneEnum.Empty]
	ys := xs.clone()

	match ys[0] {
		CustomCloneEnum.Val(gen, label) => {
			expect_equal(gen, 2)?
			expect_equal(label, "a+")?
		}
		CustomCloneEnum.Empty => expect_true(false)?
	}

	opt := make_opt_enum(CustomCloneEnum.Val(10, "b"))
	opt2 := opt.clone()
	expect_true(opt2 != null)?

	if opt2 != null {
		match opt2 {
			CustomCloneEnum.Val(gen, label) => {
				expect_equal(gen, 11)?
				expect_equal(label, "b+")?
			}
			CustomCloneEnum.Empty => expect_true(false)?
		}
	}

	w := WrapEnum(CustomCloneEnum.Val(5, "w"))
	w2 := dup_clonable(w)

	match w2.item {
		CustomCloneEnum.Val(gen, label) => {
			expect_equal(gen, 6)?
			expect_equal(label, "w+")?
		}
		CustomCloneEnum.Empty => expect_true(false)?
	}
}
