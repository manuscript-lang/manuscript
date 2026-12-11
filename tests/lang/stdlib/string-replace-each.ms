// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

test "replace_each picks the first map entry that matches at a position" {
	expect_equal("aaa".replace_each({"aa": "b", "a": "c"}), "bc")?
	expect_equal("aaa".replace_each({"a": "c", "aa": "b"}), "ccc")?
	expect_equal("banana".replace_each({"an": "AN", "na": "NA", "ban": "x"}), "xANa")?
}

test "replace_each handles multibyte keys, empty keys and empty values" {
	expect_equal(
		"héllo 🦀 wörld".replace_each({"é": "E", "🦀": "crab", "ö": ""}),
		"hEllo crab wrld",
	)?
	expect_equal("🦀🦀é".replace_each({"🦀": "🦀🦀"}), "🦀🦀🦀🦀é")?
	expect_equal("abc".replace_each({"": "x", "b": "B"}), "aBc")?
	expect_equal(
		"a<b>&".replace_each({"<": "&lt;", ">": "&gt;", "&": "&amp;"}),
		"a&lt;b&gt;&amp;",
	)?
}

test "replace_each does not rescan replacements" {
	expect_equal("x".replace_each({"x": "xx"}), "xx")?
	expect_equal("ab".replace_each({"a": "b", "b": "a"}), "ba")?
}

test "index_any reports the byte offset of the first scalar in the set" {
	expect_equal("héllo".index_any("l"), 3)?
	expect_equal("héllo".index_any("éo"), 1)?
	expect_equal("abc".index_any("z") == null, true)?
	expect_equal("abc".index_any("") == null, true)?
	expect_equal("".index_any("a") == null, true)?
	expect_equal("a🦀b".index_any("🦀"), 1)?
	expect_equal("zzzzzzzzzzk".index_any("abcdefghijk"), 10)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
