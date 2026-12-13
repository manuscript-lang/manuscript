// Token types.
export T_ERROR := 0
export T_TEXT := 1
export T_START := 2
export T_END := 3
export T_SELF_CLOSING := 4
export T_COMMENT := 5
export T_DOCTYPE := 6
// Node kinds. Scope markers sit in the active formatting list and are never in the
// tree.
export K_DOCUMENT := 0
export K_ELEMENT := 1
export K_TEXT := 2
export K_COMMENT := 3
export K_DOCTYPE := 4
export K_MARKER := 5
// Namespaces: 0 is HTML.
export NS_HTML := 0
export NS_MATH := 1
export NS_SVG := 2
// Raw-text and RCDATA elements the tokenizer reads as text up to the matching end tag
// (`plaintext` has no end tag and runs to the end of the input).
export RAW_NONE := 0
export RAW_IFRAME := 1
export RAW_NOEMBED := 2
export RAW_NOFRAMES := 3
export RAW_NOSCRIPT := 4
export RAW_PLAINTEXT := 5
export RAW_SCRIPT := 6
export RAW_STYLE := 7
export RAW_TEXTAREA := 8
export RAW_TITLE := 9
export RAW_XMP := 10
// Scopes for element searches.
export SCOPE_DEFAULT := 0
export SCOPE_LIST_ITEM := 1
export SCOPE_BUTTON := 2
export SCOPE_TABLE := 3
export SCOPE_TABLE_ROW := 4
export SCOPE_TABLE_BODY := 5
export SCOPE_SELECT := 6
// Script data tokenizer states.
export SC_DATA := 0
export SC_LESS_THAN := 1
export SC_END_TAG_OPEN := 2
export SC_ESCAPE_START := 3
export SC_ESCAPE_START_DASH := 4
export SC_ESCAPED := 5
export SC_ESCAPED_DASH := 6
export SC_ESCAPED_DASH_DASH := 7
export SC_ESCAPED_LESS_THAN := 8
export SC_ESCAPED_END_TAG_OPEN := 9
export SC_DOUBLE_ESCAPE_START := 10
export SC_DOUBLE_ESCAPED := 11
export SC_DOUBLE_ESCAPED_DASH := 12
export SC_DOUBLE_ESCAPED_DASH_DASH := 13
export SC_DOUBLE_ESCAPED_LESS_THAN := 14
export SC_DOUBLE_ESCAPE_END := 15

// The insertion modes of the HTML tree builder.
export enum InsertionMode {
	Initial
	BeforeHtml
	BeforeHead
	InHead
	AfterHead
	InBody
	Text
	InTable
	InCaption
	InColumnGroup
	InTableBody
	InRow
	InCell
	InSelect
	InSelectInTable
	InTemplate
	AfterBody
	InFrameset
	AfterFrameset
	AfterAfterBody
	AfterAfterFrameset
	IgnoreRemaining
}
