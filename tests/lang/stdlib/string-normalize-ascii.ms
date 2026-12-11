// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	NormalizationForm from "@std/string.ms",
	expect_equal from "@std/test/test.ms",
)

test "ASCII normalization is identical under every form and byte budget" {
	pattern := "aZ09\u{0}\t\n\u{7f}"
	length_list List[UInt] := [0, 1, 2, 15, 16, 17, 31, 32, 128, 4096, 1048576]

	for length in length_list {
		text := pattern.repeat((length + 7) / 8).slice(0, length)

		for form in [
			NormalizationForm.Nfc, NormalizationForm.Nfd, NormalizationForm.Nfkc,
			NormalizationForm.Nfkd
		] {
			expect_equal(text.normalize(form).get(), text.clone())?
			expect_equal(text.normalize(form, length).get(), text.clone())?

			if length > 0 {
				expect_equal(
					text.normalize(form, length - 1).err(),
					Error("limit exceeded", kind: "EOVERFLOW")
				)?
				expect_equal(
					text.normalize(form, 0).err(),
					Error("limit exceeded", kind: "EOVERFLOW")
				)?
			}
		}
	}
}

test "normalization falls back for Unicode before and after long ASCII prefixes" {
	length_list List[UInt] := [0, 1, 4096, 1048576]

	for length in length_list {
		ascii := "x".repeat(length)

		for form in [
			NormalizationForm.Nfc, NormalizationForm.Nfd, NormalizationForm.Nfkc,
			NormalizationForm.Nfkd
		] {
			expected := match form {
				Nfc => "éﬁ"
				Nfd => "e\u{301}ﬁ"
				Nfkc => "éfi"
				Nfkd => "e\u{301}fi"
			}

			expect_equal(("éﬁ" + ascii).normalize(form).get(), expected + ascii)?
			expect_equal((ascii + "éﬁ").normalize(form).get(), ascii + expected)?
		}
	}
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
