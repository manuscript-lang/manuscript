// conform: tags=maps,sets,faults,tier-core,testing
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_fault from "@std/test/test.ms",
)

type FaultKey {
	id Int
	boom_hash, boom_equals Bool
}

fn FaultKey.hash() Int {
	if self.boom_hash { panic("hash boom") }
	return self.id
}

fn FaultKey.equals(other FaultKey) Bool {
	if self.boom_equals or other.boom_equals { panic("equals boom") }
	return self.id == other.id
}

test "Map mutations abort without mutating when key hash or equals faults" {
	var m = Map[FaultKey, String]()
	for i in 0..10 {
		m.add(
			FaultKey(id: i, boom_hash: false, boom_equals: false),
			f"owned_value_long_string_{i}_abcdef",
		)
	}

	_m1 := expect_fault(
		() => {
			m.add(
				FaultKey(id: 99, boom_hash: true, boom_equals: false),
				"owned_value_long_string_boom_abcdef",
			)
		}
	)?
	expect_equal(m.length(), 10)?

	_m2 := expect_fault(
		() => {
			m.add(
				FaultKey(id: 3, boom_hash: false, boom_equals: true),
				"owned_value_long_string_boom_abcdef",
			)
		}
	)?
	expect_equal(m.length(), 10)?
	expect_equal(
		m.get(FaultKey(id: 3, boom_hash: false, boom_equals: false)),
		"owned_value_long_string_3_abcdef",
	)?

	_m3 := expect_fault(
		() => {
			m.add_default(
				FaultKey(id: 99, boom_hash: true, boom_equals: false),
				"owned_value_long_string_boom_abcdef",
			)
		}
	)?
	expect_equal(m.length(), 10)?

	_m4 := expect_fault(
		() => {
			m.remove(FaultKey(id: 3, boom_hash: false, boom_equals: true))
		}
	)?
	expect_equal(m.length(), 10)?

	_m5 := expect_fault(
		() => {
			m.update(
				FaultKey(id: 99, boom_hash: true, boom_equals: false),
				"owned_value_long_string_init_abcdef",
				v => v.clone(),
			)
		}
	)?
	expect_equal(m.length(), 10)?
}

test "Set mutations abort without mutating when key hash or equals faults" {
	var s = Set[FaultKey]()
	for i in 0..10 {
		s.add(FaultKey(id: i, boom_hash: false, boom_equals: false))
	}

	_s1 := expect_fault(
		() => {
			s.add(FaultKey(id: 99, boom_hash: true, boom_equals: false))
		}
	)?
	expect_equal(s.length(), 10)?

	_s2 := expect_fault(
		() => {
			s.add(FaultKey(id: 3, boom_hash: false, boom_equals: true))
		}
	)?
	expect_equal(s.length(), 10)?

	_s3 := expect_fault(
		() => {
			s.remove(FaultKey(id: 3, boom_hash: false, boom_equals: true))
		}
	)?
	expect_equal(s.length(), 10)?
}
