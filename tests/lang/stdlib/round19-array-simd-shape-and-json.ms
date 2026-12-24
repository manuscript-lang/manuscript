// conform: tags=stdlib,interpolation,tier-core
// conform: phase=test

import (
	CInt from "@std/c.ms",
	parse, stringify from "@std/data/json.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

type Bag {
	nums Array[Int, 3]
	tags Array[String, 2]
}

extern union RawPair {
	n CInt
	f Float32
}

test "inline and heap Array[T, N] format and round-trip through JSON without leaking" {
	nums Array[Int, 3] := [1, 2, 3]
	expect_equal(f"{nums}", "[1, 2, 3]")?

	nums_json := stringify(nums)?
	expect_equal(nums_json, "[1,2,3]")?

	nums_back := parse[Array[Int, 3]](nums_json)?
	expect_equal(nums_back[0], 1)?
	expect_equal(nums_back[1], 2)?
	expect_equal(nums_back[2], 3)?

	// Wrong length must be rejected.
	short_res := parse[Array[Int, 3]]("[1,2]")
	short_err := match short_res {
		ok(_) => false
		error(_) => true
	}
	expect_true(short_err)?

	long_res := parse[Array[Int, 3]]("[1,2,3,4]")
	long_err := match long_res {
		ok(_) => false
		error(_) => true
	}
	expect_true(long_err)?

	// Heap-allocated MK_ARRAY of String.
	tags Array[String, 2] := ["alpha", "beta"]
	expect_equal(f"{tags}", "[alpha, beta]")?

	tags_json := stringify(tags)?
	expect_equal(tags_json, "[\"alpha\",\"beta\"]")?

	tags_back := parse[Array[String, 2]](tags_json)?
	expect_equal(tags_back[0], "alpha")?
	expect_equal(tags_back[1], "beta")?

	// Partial decode error on heap MK_ARRAY must drop decoded element 0 and free buffer cleanly.
	bad_tags := parse[Array[String, 2]]("[\"allocated-str-should-not-leak\", 42]")
	bad_err := match bad_tags {
		ok(_) => false
		error(_) => true
	}
	expect_true(bad_err)?

	// Record containing both inline and heap arrays.
	bag := Bag(nums: [4, 5, 6], tags: ["x", "y"])
	bag_json := stringify(bag)?
	expect_equal(bag_json, "{\"nums\":[4,5,6],\"tags\":[\"x\",\"y\"]}")?
	bag_back := parse[Bag](bag_json)?
	expect_equal(bag_back.nums[2], 6)?
	expect_equal(bag_back.tags[1], "y")?
}

test "Simd[T, N] has accurate stride in List, formats lanes, and round-trips through JSON" {
	v := Simd[Int32, 4](fill: 5)
	expect_equal(f"{v}", "[5, 5, 5, 5]")?

	vs := [Simd[Int32, 4](fill: 1), Simd[Int32, 4](fill: 2)]
	expect_equal(f"{vs}", "[[1, 1, 1, 1], [2, 2, 2, 2]]")?

	v_json := stringify(v)?
	expect_equal(v_json, "[5,5,5,5]")?

	v_back := parse[Simd[Int32, 4]]("[10, 20, 30, 40]")?
	expect_equal(v_back.lane(0), 10)?
	expect_equal(v_back.lane(1), 20)?
	expect_equal(v_back.lane(2), 30)?
	expect_equal(v_back.lane(3), 40)?
}

test "extern union formats as opaque type name without exposing backing words" {
	u := RawPair(n: 42)
	expect_equal(f"{u}", "RawPair")?
}
