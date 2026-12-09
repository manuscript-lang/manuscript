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
// Insertion modes.
export IM_INITIAL := 0
export IM_BEFORE_HTML := 1
export IM_BEFORE_HEAD := 2
export IM_IN_HEAD := 3
export IM_AFTER_HEAD := 4
export IM_IN_BODY := 5
export IM_TEXT := 6
export IM_IN_TABLE := 7
export IM_IN_CAPTION := 8
export IM_IN_COLUMN_GROUP := 9
export IM_IN_TABLE_BODY := 10
export IM_IN_ROW := 11
export IM_IN_CELL := 12
export IM_IN_SELECT := 13
export IM_IN_SELECT_IN_TABLE := 14
export IM_IN_TEMPLATE := 15
export IM_AFTER_BODY := 16
export IM_IN_FRAMESET := 17
export IM_AFTER_FRAMESET := 18
export IM_AFTER_AFTER_BODY := 19
export IM_AFTER_AFTER_FRAMESET := 20
export IM_IGNORE_REMAINING := 21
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
