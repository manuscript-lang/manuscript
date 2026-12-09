// In-body start-tag rules, from `body_start_class`.
export S_HTML := 1
export S_HEAD_LIKE := 2
export S_BODY := 3
export S_FRAMESET := 4
export S_BLOCK := 5
export S_HEADING := 6
export S_PRE := 7
export S_FORM := 8
export S_LI := 9
export S_DD_DT := 10
export S_PLAINTEXT := 11
export S_BUTTON := 12
export S_ANCHOR := 13
export S_FORMATTING := 14
export S_NOBR := 15
export S_APPLET := 16
export S_TABLE := 17
export S_VOID_REOPEN := 18
export S_VOID := 19
export S_HR := 20
export S_IMAGE := 21
export S_TEXTAREA := 22
export S_XMP := 23
export S_IFRAME := 24
export S_NOEMBED := 25
export S_NOSCRIPT := 26
export S_SELECT := 27
export S_OPTION := 28
export S_RUBY_BASE := 29
export S_RUBY_TEXT := 30
export S_FOREIGN := 31
export S_TABLE_PART := 32
// In-body end-tag rules, from `body_end_class`.
export E_BODY := 1
export E_HTML := 2
export E_BLOCK := 3
export E_FORM := 4
export E_P := 5
export E_LI := 6
export E_DD_DT := 7
export E_HEADING := 8
export E_FORMATTING := 9
export E_APPLET := 10
export E_BR := 11
export E_TEMPLATE := 12
// Rule ids indexed by atom for `body_start_class` (0 for none).
START_CLASSES := [
	0, 13, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 16, 18, 5, 0, 5, 0, 0, 0, 0, 0, 14,
	2, 2, 0, 0, 2, 14, 0, 5, 3, 18, 12, 0, 32, 5, 0, 0, 0, 0, 0, 14, 32, 32, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0, 0, 5, 0, 5, 5, 0, 0, 5, 5, 0, 0, 0, 10, 14,
	18, 0, 0, 5, 5, 5, 14, 5, 0, 0, 0, 8, 0, 0, 0, 0, 0, 32, 4, 6, 6, 6, 6, 6, 6, 32, 5,
	0, 0, 5, 0, 0, 20, 0, 0, 1, 0, 14, 0, 0, 24, 21, 18, 18, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 18, 0, 0, 0, 0, 0, 9, 2, 0, 7, 0, 0, 5, 0, 0, 0, 0, 16, 31, 0, 0, 0, 0, 5,
	0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 15, 25, 2, 0, 0, 26, 0, 16, 5, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 28, 0, 28, 0, 5, 19, 0, 0, 0, 0, 11, 0, 0, 7, 0, 0, 0, 0, 0, 0, 29, 0, 0, 0, 0,
	0, 0, 0, 30, 30, 29, 0, 14, 0, 0, 0, 0, 2, 0, 5, 5, 27, 0, 0, 0, 0, 0, 14, 0, 0, 19,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 14, 14, 2, 0, 5, 0, 31, 0, 0, 17, 0, 32, 32, 2, 22, 32,
	32, 32, 0, 2, 32, 19, 0, 14, 0, 0, 14, 5, 0, 0, 0, 0, 0, 18, 0, 0, 0, 23
]

// In-body start-tag rule for an atom, as one of the `S_*` constants (0 for none).
export fn body_start_class(atom Int) Int {
	i := atom.to_uint64() or 0
	if i == 0 or i >= START_CLASSES.length() { return 0 }

	return START_CLASSES[i]
}

// Rule ids indexed by atom for `body_end_class` (0 for none).
END_CLASSES := [
	0, 9, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 10, 0, 3, 0, 3, 0, 0, 0, 0, 0, 9, 0,
	0, 0, 0, 0, 9, 0, 3, 1, 11, 3, 0, 0, 3, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 3, 0, 3, 3, 0, 0, 3, 3, 0, 0, 0, 7, 9, 0, 0, 0, 3,
	3, 3, 9, 3, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 8, 8, 0, 3, 0, 0, 3, 0, 0,
	0, 0, 0, 2, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 6, 0, 0, 3, 0, 0, 3, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 3, 9, 0, 0, 0, 0, 0, 0, 10, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0,
	0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0,
	0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 9, 0, 0,
	3, 0, 0, 0, 0, 0, 0, 0, 0, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 9, 3, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0
]

// In-body end-tag rule for an atom, as one of the `E_*` constants (0 for none).
export fn body_end_class(atom Int) Int {
	i := atom.to_uint64() or 0
	if i == 0 or i >= END_CLASSES.length() { return 0 }

	return END_CLASSES[i]
}
