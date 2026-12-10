// conform: tags=closures,control-flow,faults,formatter,generics,match,modules,optional,stdlib-string,stdlib-testing,strings,testing,tier-stdlib,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/stdlib/typed-normalization.ms
import (
	NormalizationForm from "@std/string.ms",
	expect_equal from "@std/test/test.ms",
)

test "typed Unicode forms normalize" {
	decomposed := "é"
	expect_equal(decomposed.normalize(NormalizationForm.Nfc).get(), "é")?
	expect_equal("é".normalize(NormalizationForm.Nfd).get(), decomposed)?
	expect_equal("ﬁ".normalize(NormalizationForm.Nfkc).get(), "fi")?
	expect_equal("ﬁ".normalize(NormalizationForm.Nfkd).get(), "fi")?
}

test "typed normalization keeps UTF-8 byte budgets and domain errors" {
	form := NormalizationForm.Nfc
	expect_equal("é".normalize(form, 2).get(), "é")?
	expect_equal("".normalize(form, 0).get(), "")?
	expect_equal(
		"é".normalize(form, 1).err(), Error("limit exceeded", kind: "EOVERFLOW")
	)?
	expect_equal(
		"x".normalize(form, 0).err(), Error("limit exceeded", kind: "EOVERFLOW")
	)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
