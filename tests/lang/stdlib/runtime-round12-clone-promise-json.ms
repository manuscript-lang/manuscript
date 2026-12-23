// conform: tags=stdlib,tier-stdlib
// conform: phase=test
import (
	PromiseOptions, complete, deferred, promise,
	wait_first from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	* as json from "@std/data/json.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
	milliseconds, sleep from "@std/time.ms",
)

type BoomClone {
	tag String
	boom Bool
}

fn BoomClone.clone() BoomClone {
	if self.boom { panic("boom-clone") }
	return BoomClone(tag: self.tag.clone(), boom: self.boom)
}

fn BoomClone.equals(other &BoomClone) Bool {
	return self.tag == other.tag and self.boom == other.boom
}

fn BoomClone.hash() Int {
	return self.tag.hash()
}

fn boom_item(prefix &String, boom Bool) BoomClone {
	return BoomClone(tag: prefix.repeat(8), boom: boom)
}

test "List.clone and List.distinct clean up cloned prefix on panicking clone" {
	r_clone := promise(
		() => {
			xs := [
				boom_item("a-", false), boom_item("b-", true), boom_item("c-", false)
			]
			ys := xs.clone()
			return ok((ys.length() + xs.length()).to_int() or 0)
		}
	).wait()
	_ := expect_error(r_clone)?

	r_distinct_small := promise(
		() => {
			xs := [boom_item("d0-", false), boom_item("d1-", true)]
			ys := xs.distinct()
			return ok(ys.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r_distinct_small)?

	// Exceed DISTINCT_HASH_THRESHOLD (16) to exercise hashed seen map path
	r_distinct_hashed := promise(
		() => {
			var xs List[BoomClone] = []
			for i in 0..20 {
				xs.append(boom_item(f"h{i}-", i == 19))
			} ys := xs.distinct()
			return ok(ys.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r_distinct_hashed)?
}

test "Map and Set operations clean up on panicking key/value clone" {
	r_map_val := promise(
		() => {
			var m Map[String, BoomClone] = {}
			m["k0-".repeat(8)] = boom_item("v0-", false)
			m["k1-".repeat(8)] = boom_item("v1-", true)

			m2 := m.clone()
			return ok((m2.length() + m.length()).to_int() or 0)
		}
	).wait()
	_ := expect_error(r_map_val)?

	r_map_key := promise(
		() => {
			var m Map[BoomClone, String] = {}
			m[boom_item("mk0-", false)] = "val0-".repeat(8)
			m[boom_item("mk1-", true)] = "val1-".repeat(8)

			m2 := m.clone()
			return ok((m2.length() + m.length()).to_int() or 0)
		}
	).wait()
	_ := expect_error(r_map_key)?

	r_set_values := promise(
		() => {
			var s Set[BoomClone] = Set[BoomClone]()
			s.add(boom_item("sv0-", false))
			s.add(boom_item("sv1-", true))

			vs := s.values()
			return ok(vs.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r_set_values)?

	r_map_get := promise(
		() => {
			var m Map[String, BoomClone] = {}
			m["k"] = boom_item("gv-", true)

			v := m.get("k")
			return ok(if v != null { 1 } else { 0 })
		}
	).wait()
	_ := expect_error(r_map_get)?

	r_map_merge := promise(
		() => {
			var dst Map[String, BoomClone] = {}
			dst["keep-".repeat(8)] = boom_item("keep-", false)

			var src Map[String, BoomClone] = {}
			src["s0-".repeat(8)] = boom_item("s0-", false)
			src["s1-".repeat(8)] = boom_item("s1-", true)
			dst.merge(src)
			return ok(dst.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r_map_merge)?

	r_map_update := promise(
		() => {
			var m Map[BoomClone, String] = {}
			k := boom_item("uk-", true)
			m.update(k, "init-".repeat(8), (v) => v.concat("!"))
			return ok(m.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r_map_update)?

	r_set_union := promise(
		() => {
			var s Set[BoomClone] = Set[BoomClone]()
			s.add(boom_item("su0-", false))

			var other Set[BoomClone] = Set[BoomClone]()
			other.add(boom_item("su1-", false))
			other.add(boom_item("su2-", true))

			u := s.union(other)
			return ok(u.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r_set_union)?
}

test "wait_first races deferred promises without running slow first promise inline" {
	slow := deferred[Int](
		(id) => {
			void sleep(milliseconds(200)).wait()
			complete(id, ok(1))
		}
	)

	fast := deferred[Int](
		(id) => {
			complete(id, ok(2))
		}
	)
	won := expect_ok(wait_first([slow, fast]))?
	expect_equal(won, 2)?
}

test "Promise.wait with promise timeout settles cleanly when timer fires" {
	for iter in 0..5 {
		void iter

		p := promise(
			() => {
				_ := "allocated-".repeat(8)
				void sleep(milliseconds(200)).wait()
				return ok(42)
			},
			PromiseOptions(timeout: milliseconds(5)),
		)

		res := p.wait()
		err := expect_error(res)?
		expect_equal(err.kind, "ETIMEDOUT")?
	}
}

fn panic_json_default() String {
	panic("boom-json-default")
	return ""
}

type BoomJsonRec {
	name String
	tag String = panic_json_default()
}

type BoomJsonWrap {
	items List[BoomJsonRec]
}

test "json.parse panicking field default cleans up decoded fields on stream and tree paths" {
	// Direct streaming path: root record with heap String field before panicking
	// default
	r_stream := promise(
		() => {
			_ := json.parse[BoomJsonRec](
				"{\"name\": \"heap-stream-string-1234567890\"}"
			)
			return ok(0)
		}
	).wait()
	_ := expect_error(r_stream)?

	// Direct streaming path inside List: 1st element succeeds, 2nd panics in default
	r_list := promise(
		() => {
			_ := json.parse[BoomJsonWrap](
				"{\"items\": [{\"name\": \"ok1-1234567890123456\", \"tag\": \"t1-1234567890123456\"}, {\"name\": \"ok2-1234567890123456\"}]}"
			)
			return ok(0)
		}
	).wait()
	_ := expect_error(r_list)?

	// Tree-decode fallback path (Map root forces tree decode in decode.ms)
	r_tree := promise(
		() => {
			_ := json.parse[Map[String, BoomJsonRec]](
				"{\"a\": {\"name\": \"ok1-1234567890123456\", \"tag\": \"t1-1234567890123456\"}, \"b\": {\"name\": \"ok2-1234567890123456\"}}"
			)
			return ok(0)
		}
	).wait()
	_ := expect_error(r_tree)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
