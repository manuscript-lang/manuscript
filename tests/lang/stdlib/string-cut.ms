// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_null, expect_ok, expect_value from "@std/test/test.ms"

test "prefix and suffix cuts remove exactly one match" {
	"preprefix".cut_prefix("pre").clone() | expect_value? | expect_equal("prefix")?
	"suffixfix".cut_suffix("fix").clone() | expect_value? | expect_equal("suffix")?
	"é🙂中".cut_prefix("é🙂").clone() | expect_value? | expect_equal("中")?
	"é🙂中".cut_suffix("🙂中").clone() | expect_value? | expect_equal("é")?
	"same".cut_prefix("same").clone() | expect_value? | expect_equal("")?
	"same".cut_suffix("same").clone() | expect_value? | expect_equal("")?
	"".cut_prefix("").clone() | expect_value? | expect_equal("")?
	"".cut_suffix("").clone() | expect_value? | expect_equal("")?
	"é🙂".cut_prefix("").clone() | expect_value? | expect_equal("é🙂")?
	"é🙂".cut_suffix("").clone() | expect_value? | expect_equal("é🙂")?
	"e\u{301}".cut_prefix("é") | expect_null?
	"é".cut_suffix("e\u{301}") | expect_null?
	"prefix".cut_prefix("fix") | expect_null?
	"suffix".cut_suffix("suf") | expect_null?
	"".cut_prefix("x") | expect_null?
	"".cut_suffix("x") | expect_null?
	"x".cut_prefix("longer") | expect_null?
	"x".cut_suffix("longer") | expect_null?
}

test "affix cuts work as bound methods and labeled calls" {
	text := "é=🙂=中"
	cut_prefix := text.cut_prefix
	cut_suffix := text.cut_suffix
	(cut_prefix("é=").clone() | expect_value? | expect_equal("🙂=中")?)
	(text.cut_suffix(suffix: "=中").clone() | expect_value? | expect_equal("é=🙂")?)
	(cut_suffix("=中").clone() | expect_value? | expect_equal("é=🙂")?)
	text | expect_equal("é=🙂=中")?
}

test "large affix cuts preserve text and reject missing affixes" {
	middle := "é🙂".repeat(32768)
	text := "start:".concat(middle).concat(":end")
	(
		text.cut_prefix("start:").clone() | expect_value? | expect_equal(
			middle.concat(":end")
		)?
	)
	(
		text.cut_suffix(":end").clone() | expect_value? | expect_equal(
			"start:".concat(middle)
		)?
	)
	text.cut_prefix("absent") | expect_null?
	text.cut_suffix("absent") | expect_null?
}

// Independent byte comparisons verify exact matching without normalization: a valid
// UTF-8 affix starts on a scalar boundary, so a byte match is a scalar match.
fn check_affix(text, affix String, prefix Bool) Void! {
	actual := if prefix {
		text.cut_prefix(affix).clone()
	} else {
		text.cut_suffix(affix).clone()
	}
	if affix.length() > text.length() { return actual | expect_null }

	text_bytes := text.to_bytes()
	affix_bytes := affix.to_bytes()
	start := if prefix { 0 } else { text.length() - affix.length() }
	for offset in 0..affix.length() {
		if text_bytes[start + offset] != affix_bytes[offset] {
			return actual | expect_null
		}
	}

	kept_start := if prefix { affix.length() } else { 0 }
	kept_end := if prefix { text.length() } else { start }
	expected := text.slice(kept_start, kept_end)
	return (
		actual
		| expect_value?
		| expect_equal(expected)
	)
}

test "affix cuts agree with an independent scalar oracle" {
	alphabet := ["a", "é", "🙂", "\u{301}", "\u{0}"]
	affixes := ["", "a", "é", "🙂", "\u{301}", "\u{0}", "aa", "é🙂", "🙂é", "absent"]

	for first in alphabet {
		for second in alphabet {
			for third in alphabet {
				text := first.concat(second).concat(third)

				for affix in affixes {
					check_affix(text, affix, true)?
					check_affix(text, affix, false)?
				}
			}
		}
	}
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
