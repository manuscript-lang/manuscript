// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

test "index_of_byte agrees with a scan across the inline window and the runtime" {
	text := "abc,defghijklmnopqrstuvwxyz,\n0123456789012345678901234567890,x"
	b := text.to_bytes()
	var found = List[UInt]()
	var at UInt = 0

	while true {
		i := b.index_of_byte(44, at)

		if i != null {
			found.append(i)
			at = i + 1
		} else {
			break
		}
	}

	expect_equal(found, [3, 27, 60])?
	expect_equal(b.index_of_byte(10, 0), 28)?
	expect_equal(b.index_of_byte(122, 0), 26)?
	expect_equal(b.index_of_byte(255, 0), null)?
	expect_equal(b.index_of_byte(44, 100), null)?
	expect_equal(b.index_of_byte(120, 62), null)?
	expect_equal("short".to_bytes().index_of_byte(116, 0), 4)?
	expect_equal("".to_bytes().index_of_byte(0, 0), null)?
	expect_equal("0123456789abcdefg".to_bytes().index_of_byte(103, 0), 16)?
	expect_equal("0123456789abcdef".to_bytes().index_of_byte(102, 0), 15)?
	expect_equal("0123456789abcdef".to_bytes().index_of_byte(102, 1), 15)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
