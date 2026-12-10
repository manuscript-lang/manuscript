// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	NormalizationForm from "@std/string.ms",
	expect_equal from "@std/test/test.ms",
)

type BudgetCase {
	form NormalizationForm
	text, expected String
}

test "normalization preserves all four forms and literal replacement characters" {
	expect_equal("e\u{301}".normalize(NormalizationForm.Nfc).get(), "é")?
	expect_equal("é".normalize(NormalizationForm.Nfd).get(), "e\u{301}")?
	expect_equal("ﬁ①".normalize(NormalizationForm.Nfkc).get(), "fi1")?
	expect_equal("ﬁ①".normalize(NormalizationForm.Nfkd).get(), "fi1")?
	expect_equal("a\u{315}\u{300}".normalize(NormalizationForm.Nfc).get(), "à\u{315}")?
	expect_equal(
		"a\u{315}\u{300}".normalize(NormalizationForm.Nfd).get(), "a\u{300}\u{315}"
	)?
	expect_equal("각".normalize(NormalizationForm.Nfd).get(), "각")?

	for form in [
		NormalizationForm.Nfc, NormalizationForm.Nfd, NormalizationForm.Nfkc,
		NormalizationForm.Nfkd
	] {
		expect_equal("a\u{fffd}\u{0}".normalize(form).get(), "a\u{fffd}\u{0}")?
		expect_equal("".normalize(form, 0).get(), "")?
	}
}

test "normalization keeps exact exceeded and zero budgets" {
	for normalization in [
		BudgetCase(NormalizationForm.Nfc, "e\u{301}", "é"),
		BudgetCase(NormalizationForm.Nfd, "é", "e\u{301}"),
		BudgetCase(NormalizationForm.Nfkc, "ﬁ①", "fi1"),
		BudgetCase(NormalizationForm.Nfkd, "ﬁ①", "fi1")
	] {
		size := normalization.expected.length()
		expect_equal(
			normalization.text.normalize(normalization.form, size).get(),
			normalization.expected.clone()
		)?
		expect_equal(
			normalization.text.normalize(normalization.form, size - 1).err(),
			Error("limit exceeded", kind: "EOVERFLOW")
		)?
		expect_equal(
			normalization.text.normalize(normalization.form, 0).err(),
			Error("limit exceeded", kind: "EOVERFLOW")
		)?
	}
}

test "normalization retains lookahead across a complete combining segment" {
	text := "a" + "\u{315}\u{300}".repeat(32)
	decomposed := "a" + "\u{300}".repeat(32) + "\u{315}".repeat(32)
	composed := "à" + "\u{300}".repeat(31) + "\u{315}".repeat(32)
	expect_equal(text.normalize(NormalizationForm.Nfc).get(), composed.clone())?
	expect_equal(text.normalize(NormalizationForm.Nfd).get(), decomposed.clone())?
	expect_equal(text.normalize(NormalizationForm.Nfkc).get(), composed)?
	expect_equal(text.normalize(NormalizationForm.Nfkd).get(), decomposed)?
	expect_equal(
		text.normalize(NormalizationForm.Nfc, 0).err(),
		Error("limit exceeded", kind: "EOVERFLOW")
	)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
