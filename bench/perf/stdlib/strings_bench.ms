import words from "./src/harness.ms"

type BenchData {
	text, text_5, text_6, text_7, text_9, text_10 String
}

fn make_fixture() BenchData {
	text := words(2000).join(" ")
	text_5 := words(2000).join(" ")
	text_6 := words(2000).join(" ")
	text_7 := words(2000).join(" ")
	text_9 := words(2000).join(" ")
	text_10 := words(2000).join(" ")
	return BenchData(
		text: text, text_5: text_5, text_6: text_6, text_7: text_7, text_9: text_9,
		text_10: text_10
	)
}

bench "string.append_builder" per 100000 {
	var sb = ""
	i_end UInt := 100000
	for i in 0..i_end {
		sb += "x"
	}
	sb.length()
}

bench "string.concat" per 20000 {
	var s = ""
	i_end UInt := 20000
	for i in 0..i_end {
		s = s.concat("x")
	}
	s.length()
}

bench "string.append_interpolated" per 20000 {
	var s = ""
	i_end UInt := 20000
	for i in 0..i_end {
		s += f"item-{i},"
	}
	s.length()
}

bench "string.split" per 200 {
	var n UInt = 0
	i_end UInt := 200
	for i in 0..i_end {
		n += fixture.text.split(" ").length()
	}
	n
}

bench "string.replace" per 200 {
	var n UInt = 0
	i_end UInt := 200
	for i in 0..i_end {
		n = (n + fixture.text_5.replace("word", "w").length())
	}
	n
}

bench "string.contains" per 2000 {
	var n UInt = 0
	i_end UInt := 2000
	for i in 0..i_end {
		if fixture.text_6.contains("word976 word0") { n += 1 }
	}
	n
}

bench "string.upper" per 200 {
	var n UInt = 0
	i_end UInt := 200
	for i in 0..i_end {
		n += fixture.text_7.upper().length()
	}
	n
}

bench "string.trim" per 100000 {
	var n UInt = 0
	i_end UInt := 100000
	for i in 0..i_end {
		n += "  padded  ".trim().length()
	}
	n
}

bench "string.index_char_at" per 100000 {
	var n = 0
	i_end UInt := 100000
	for i in 0..i_end {
		n += fixture.text_9.scalar_at(i % 5000, 0)
	}
	n
}

bench "string.chars" per 20 {
	var n UInt = 0
	i_end UInt := 20
	for i in 0..i_end {
		n += fixture.text_10.chars().length()
	}
	n
}

bench "string.parse_int" per 100000 {
	var n = 0
	i_end UInt := 100000
	for i in 0..i_end {
		n += "12345".parse_int() or 0
	}
	n
}

bench "string.interpolate" per 100000 {
	var n UInt = 0
	i_end UInt := 100000
	for i in 0..i_end {
		n += f"item {i} of {n}".length()
	}
	n
}
