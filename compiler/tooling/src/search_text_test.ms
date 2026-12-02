import (
	expect_equal, expect_true from "@std/test/test.ms",

	edit_distance, is_subsequence, one_spaced, symbol_name_rank from "./search_text.ms",
)

test "one_spaced folds whitespace runs" {
	expect_equal(one_spaced("  fn  a(\n\tx Int)  "), "fn a( x Int)")?
	expect_equal(one_spaced("   "), "")?
}

test "is_subsequence needs the bytes in order" {
	expect_true(is_subsequence("jsp", "json_parse"))?
	expect_true(not is_subsequence("psj", "json_parse"))?
}

test "edit_distance counts swaps once and stops at the limit" {
	expect_equal(edit_distance("parse", "parse", 2), 0)?
	expect_equal(edit_distance("prase", "parse", 2), 1)?
	expect_equal(edit_distance("parse", "paste", 2), 2)?
	expect_equal(edit_distance("a", "abcdef", 2), 3)?
}

test "symbol_name_rank orders exact, prefix, substring, subsequence and near misses" {
	expect_equal(symbol_name_rank("json.parse", "parse"), 0)?
	expect_equal(symbol_name_rank("json.parse", "JSON_parse"), 0)?
	expect_equal(symbol_name_rank("read_file", "read"), 1)?
	expect_equal(symbol_name_rank("read_file", "file"), 2)?
	expect_equal(symbol_name_rank("read_file", "rdfl"), 3)?
	expect_equal(symbol_name_rank("tokenize", "tokenzie"), 4)?
	expect_equal(symbol_name_rank("read_file", "zzz"), -1)?
	expect_equal(symbol_name_rank("read_file", ""), -1)?
}
