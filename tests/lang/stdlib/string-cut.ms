// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_null, expect_ok, expect_value from "@std/test/test.ms"

test "prefix and suffix cuts remove exactly one match" {
	expect_equal(expect_value("preprefix".cut_prefix("pre").clone())?, "prefix")?
	expect_equal(expect_value("suffixfix".cut_suffix("fix").clone())?, "suffix")?
	expect_equal(expect_value("é🙂中".cut_prefix("é🙂").clone())?, "中")?
	expect_equal(expect_value("é🙂中".cut_suffix("🙂中").clone())?, "é")?
	expect_equal(expect_value("same".cut_prefix("same").clone())?, "")?
	expect_equal(expect_value("same".cut_suffix("same").clone())?, "")?
	expect_equal(expect_value("".cut_prefix("").clone())?, "")?
	expect_equal(expect_value("".cut_suffix("").clone())?, "")?
	expect_equal(expect_value("é🙂".cut_prefix("").clone())?, "é🙂")?
	expect_equal(expect_value("é🙂".cut_suffix("").clone())?, "é🙂")?
	expect_null("e\u{301}".cut_prefix("é"))?
	expect_null("é".cut_suffix("e\u{301}"))?
	expect_null("prefix".cut_prefix("fix"))?
	expect_null("suffix".cut_suffix("suf"))?
	expect_null("".cut_prefix("x"))?
	expect_null("".cut_suffix("x"))?
	expect_null("x".cut_prefix("longer"))?
	expect_null("x".cut_suffix("longer"))?
}

test "affix cuts work as bound methods and labeled calls" {
	text := "é=🙂=中"
	cut_prefix := text.cut_prefix
	cut_suffix := text.cut_suffix
	(expect_equal(expect_value(cut_prefix("é=").clone())?, "🙂=中")?)
	(expect_equal(expect_value(text.cut_suffix(suffix: "=中").clone())?, "é=🙂")?)
	(expect_equal(expect_value(cut_suffix("=中").clone())?, "é=🙂")?)
	expect_equal(text, "é=🙂=中")?
}

test "large affix cuts preserve text and reject missing affixes" {
	middle := "é🙂".repeat(32768)
	text := "start:".concat(middle).concat(":end")
	(
		expect_equal(
			expect_value(text.cut_prefix("start:").clone())?, middle.concat(":end")
		)?
	)
	(
		expect_equal(
			expect_value(text.cut_suffix(":end").clone())?, "start:".concat(middle)
		)?
	)
	expect_null(text.cut_prefix("absent"))?
	expect_null(text.cut_suffix("absent"))?
}

// Independent byte comparisons verify exact matching without normalization: a valid
// UTF-8 affix starts on a scalar boundary, so a byte match is a scalar match.
fn check_affix(text, affix &String, prefix Bool) Void! {
	actual := if prefix {
		text.cut_prefix(affix).clone()
	} else {
		text.cut_suffix(affix).clone()
	}
	if affix.length() > text.length() { return expect_null(actual) }

	text_bytes := text.to_bytes()
	affix_bytes := affix.to_bytes()
	var start UInt = 0
	if not prefix { start = text.length() - affix.length() }
	for offset in 0..affix.length() {
		if text_bytes[start + offset] != affix_bytes[offset] {
			return expect_null(actual)
		}
	}

	var kept_start UInt = 0
	var kept_end = start

	if prefix {
		kept_start = affix.length()
		kept_end = text.length()
	}

	expected := text.slice(kept_start, kept_end)
	return (expect_equal(expect_value(actual)?, expected))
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
