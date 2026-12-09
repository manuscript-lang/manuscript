// conform: tags=ownership,records
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Tables {
	flag UInt32 = 0
	ids List[UInt32] = []
}

type Frame {
	items List[Int]
	cursor UInt32
	tables Tables = Tables()
}

// `frame.tables` follows a four-byte field, so its leaves lie at other offsets in `frame`
// than `Tables` has alone and the field cannot be addressed where it lies. The bind
// still takes the field out of the record: the assignment after it drops the hole, not
// what the bound name holds.
fn rebuild(move tables Tables) Tables {
	var frame = Frame([1], 0, tables: tables)
	frame.tables.ids.append(7)

	taken := frame.tables
	frame.tables = Tables()
	return taken
}

test "a nested record bound out of a record, then replaced, stays whole" {
	var tables = Tables()
	rounds UInt := 50

	for round in 0..rounds {
		tables = rebuild(tables)
		expect_equal(tables.ids.length(), round + 1)?
	}
}
