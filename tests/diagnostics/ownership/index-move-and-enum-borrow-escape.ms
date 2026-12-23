// conform: tags=ownership,alternatives,maps,diagnostics,tier-core
// conform: phase=check

fn consume(s String) UInt {
	return s.length()
}

fn use_moved_index_key(m &Map[String, Int]) Int {
	k := "key_".repeat(12)
	_ := consume(k)
	return m[k]
}

type TextRef {
	text &String
}

enum BorrowedText {
	Empty
	View(ref TextRef)
}

fn escape_enum_borrow() BorrowedText {
	local := "temp_".repeat(12)
	return BorrowedText.View(ref: TextRef(text: local))
}
