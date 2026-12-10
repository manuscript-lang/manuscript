// conform: tags=alternatives,match,tier-core,testing
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A two-case alternative takes a one-byte tag when a payload leaf shares its word and a word tag when none can;
// both copy, move through a list and read back the same.
enum Small {
	Flag(on Bool)
	Count(n Int8)
}

enum Wide {
	Failed(why String)
	Total(sum Int)
}

fn read_small(s Small) Int {
	match s {
		Flag(on) => {
			if on { return 100 }
			return 0
		}
		Count(n) => {
			return n.to_int()
		}
	}
}

fn read_wide(w &Wide) Int {
	match w {
		Failed(why) => {
			return why.length().to_int() or 0
		}
		Total(sum) => {
			return sum
		}
	}
}

test "a byte-tagged alternative reads back through a list and a clone" {
	smalls := [Small.Flag(true), Small.Count(-7), Small.Flag(false)]
	expect_equal(read_small(smalls[0]) + read_small(smalls[1]) + read_small(smalls[2]), 93)?
	copy := smalls.clone()
	expect_equal(read_small(copy[1]), -7)?
}

test "a word-tagged alternative owns its string and clones it" {
	wides := [Wide.Failed("bad"), Wide.Total(41)]
	expect_equal(read_wide(wides[0]), 3)?
	expect_equal(read_wide(wides.clone()[1]), 41)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
