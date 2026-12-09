// conform: tags=strings,tier-core
// conform: phase=run
// `view` is a borrowed part of the text: a long one is not copied, and it reads, compares and
// nests like the same part made by `slice`, at the ends and at scalar boundaries.
fn main() Int {
	text := "the quick brown fox jumps over the lazy dog and keeps running far away from here"
	var n UInt = 0
	i_end UInt := 60

	for i in 0..i_end {
		v := text.view(i, i + 17)
		n += v.length() + v.scalar_length()
	}

	print(n)

	whole := text.view(0, text.length())
	print(whole == text)
	print(text.view(4, 9) == text.slice(4, 9))
	print(text.view(4, 40).view(2, 30) == text.slice(6, 34))
	print(text.view(10, 10).is_empty())

	kept := text.view(4, 40).clone()
	print(kept.upper())

	words := "héllo wörld, naïve café résumé and some more text to make it long".view(
		0, 40
	)
	print(words.scalar_length())
	print(words.view(1, 3))

	var total UInt = 0
	i_end UInt := 2000
	for i in 0..i_end {
		total += text.view(i % 40, 70).length()
	}
	print(total)
	return 0
}
