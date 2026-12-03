# A match needs a matchable scrutinee

`check_match` reports a scrutinee that is not an enum, an interface value, an
Optional, a Result, Int, String or Bool (`unmatchable`), and then leaves its arms
unchecked, as C does. A function body that has an error of its own reports no
fallthrough (`check_hir_fallthrough`): the error stands in for the paths it hid.
