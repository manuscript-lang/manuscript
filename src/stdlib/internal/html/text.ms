import (
	Bytes from "@std/bytes.ms",

	ascii_lower from "@std/internal/text/ascii.ms",
)

// Compares lower-cased `src[start, end)` against `name` (<0, 0, >0).
fn compare_fold(src &Bytes, start, end UInt, name &Bytes) Int {
	len := end - start
	n := name.length()
	limit := if len < n { len } else { n }

	for i in 0..limit {
		a := ascii_lower(src[start + i])
		b := name[i]
		if a != b { return a.to_int() - b.to_int() }
	}

	if len < n { return -1 }
	if len > n { return 1 }

	return 0
}

// The atom of the lower-cased name `src[start, end)`, or 0 when it is not a known tag
// name. Binary-searches sorted `ATOM_NAMES[1..]`.
export fn atom_of_range(src &Bytes, start, end UInt) Int {
	if end <= start { return 0 }

	var lo UInt = 1
	var hi = ATOM_NAMES.length()

	while lo < hi {
		mid := lo + (hi - lo) / 2
		cmp := compare_fold(src, start, end, ATOM_NAMES[mid].view_bytes())
		if cmp == 0 { return mid.to_int() or 0 }

		if cmp < 0 {
			hi = mid
		} else {
			lo = mid + 1
		}
	}

	return 0
}

// The atom of a name that is already a string; only a few mixed-case names matter.
export fn atom_of_text(name &String) Int {
	if name == "foreignObject" { return A_FOREIGNOBJECT }
	return 0
}

export A_A := 1
export A_ADDRESS := 8
export A_ANNOTATION_XML := 15
export A_BASE := 27
export A_BASEFONT := 28
export A_BGSOUND := 31
export A_BODY := 35
export A_BR := 36
export A_BUTTON := 37
export A_CAPTION := 39
export A_COL := 47
export A_COLGROUP := 48
export A_DD := 62
export A_DIV := 73
export A_DT := 78
export A_FONT := 86
A_FOREIGNOBJECT := 89
export A_FORM := 91
export A_FRAME := 97
export A_FRAMESET := 98
A_H1 := 99
A_H6 := 104
export A_HEAD := 105
export A_HTML := 115
export A_IFRAME := 120
export A_IMG := 122
export A_INPUT := 123
export A_KEYGEN := 136
export A_LI := 142
export A_LINK := 143
export A_LISTING := 145
export A_MALIGNMARK := 149
export A_MATH := 154
export A_META := 161
export A_MGLYPH := 164
export A_NOBR := 176
export A_NOEMBED := 177
export A_NOFRAMES := 178
export A_NOSCRIPT := 181
export A_OL := 184
export A_OPTGROUP := 272
export A_OPTION := 274
export A_P := 276
export A_PLAINTEXT := 282
export A_PRE := 285
export A_RTC := 302
export A_RUBY := 303
export A_SCRIPT := 309
export A_SELECT := 313
export A_STYLE := 334
export A_SVG := 338
export A_TABLE := 341
export A_TBODY := 343
export A_TD := 344
export A_TEMPLATE := 345
export A_TEXTAREA := 346
export A_TFOOT := 347
export A_TH := 348
export A_THEAD := 349
export A_TITLE := 351
export A_TR := 352
export A_UL := 359
export A_XMP := 369
// Atom names, indexed by atom; 0 is no atom.
ATOM_NAMES := [
	"", "a", "abbr", "accept", "accept-charset", "accesskey", "acronym", "action",
	"address", "align", "allowfullscreen", "allowpaymentrequest", "allowusermedia",
	"alt", "annotation", "annotation-xml", "applet", "area", "article", "as", "aside",
	"async", "audio", "autocomplete", "autofocus", "autoplay", "b", "base", "basefont",
	"bdi", "bdo", "bgsound", "big", "blink", "blockquote", "body", "br", "button",
	"canvas", "caption", "center", "challenge", "charset", "checked", "cite", "class",
	"code", "col", "colgroup", "color", "cols", "colspan", "command", "content",
	"contenteditable", "contextmenu", "controls", "coords", "crossorigin", "data",
	"datalist", "datetime", "dd", "default", "defer", "del", "desc", "details", "dfn",
	"dialog", "dir", "dirname", "disabled", "div", "dl", "download", "draggable",
	"dropzone", "dt", "em", "embed", "enctype", "face", "fieldset", "figcaption",
	"figure", "font", "footer", "for", "foreignObject", "foreignobject", "form",
	"formaction", "formenctype", "formmethod", "formnovalidate", "formtarget", "frame",
	"frameset", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "headers",
	"height", "hgroup", "hidden", "high", "hr", "href", "hreflang", "html",
	"http-equiv", "i", "icon", "id", "iframe", "image", "img", "input", "inputmode",
	"ins", "integrity", "is", "isindex", "ismap", "itemid", "itemprop", "itemref",
	"itemscope", "itemtype", "kbd", "keygen", "keytype", "kind", "label", "lang",
	"legend", "li", "link", "list", "listing", "loop", "low", "main", "malignmark",
	"manifest", "map", "mark", "marquee", "math", "max", "maxlength", "media",
	"mediagroup", "menu", "menuitem", "meta", "meter", "method", "mglyph", "mi", "min",
	"minlength", "mn", "mo", "ms", "mtext", "multiple", "muted", "name", "nav", "nobr",
	"noembed", "noframes", "nomodule", "nonce", "noscript", "novalidate", "object",
	"ol", "onabort", "onafterprint", "onautocomplete", "onautocompleteerror",
	"onauxclick", "onbeforeprint", "onbeforeunload", "onblur", "oncancel", "oncanplay",
	"oncanplaythrough", "onchange", "onclick", "onclose", "oncontextmenu", "oncopy",
	"oncuechange", "oncut", "ondblclick", "ondrag", "ondragend", "ondragenter",
	"ondragexit", "ondragleave", "ondragover", "ondragstart", "ondrop",
	"ondurationchange", "onemptied", "onended", "onerror", "onfocus", "onhashchange",
	"oninput", "oninvalid", "onkeydown", "onkeypress", "onkeyup", "onlanguagechange",
	"onload", "onloadeddata", "onloadedmetadata", "onloadend", "onloadstart",
	"onmessage", "onmessageerror", "onmousedown", "onmouseenter", "onmouseleave",
	"onmousemove", "onmouseout", "onmouseover", "onmouseup", "onmousewheel",
	"onoffline", "ononline", "onpagehide", "onpageshow", "onpaste", "onpause", "onplay",
	"onplaying", "onpopstate", "onprogress", "onratechange", "onrejectionhandled",
	"onreset", "onresize", "onscroll", "onsecuritypolicyviolation", "onseeked",
	"onseeking", "onselect", "onshow", "onsort", "onstalled", "onstorage", "onsubmit",
	"onsuspend", "ontimeupdate", "ontoggle", "onunhandledrejection", "onunload",
	"onvolumechange", "onwaiting", "onwheel", "open", "optgroup", "optimum", "option",
	"output", "p", "param", "pattern", "picture", "ping", "placeholder", "plaintext",
	"playsinline", "poster", "pre", "preload", "progress", "prompt", "public", "q",
	"radiogroup", "rb", "readonly", "referrerpolicy", "rel", "required", "reversed",
	"rows", "rowspan", "rp", "rt", "rtc", "ruby", "s", "samp", "sandbox", "scope",
	"scoped", "script", "seamless", "search", "section", "select", "selected", "shape",
	"size", "sizes", "slot", "small", "sortable", "sorted", "source", "spacer", "span",
	"spellcheck", "src", "srcdoc", "srclang", "srcset", "start", "step", "strike",
	"strong", "style", "sub", "summary", "sup", "svg", "system", "tabindex", "table",
	"target", "tbody", "td", "template", "textarea", "tfoot", "th", "thead", "time",
	"title", "tr", "track", "translate", "tt", "type", "typemustmatch", "u", "ul",
	"updateviacache", "usemap", "value", "var", "video", "wbr", "width", "workertype",
	"wrap", "xmp"
]

// The name of an atom.
export fn atom_name(atom Int) String {
	return ATOM_NAMES.get_or(atom.to_uint64() or 0, "").clone()
}

// Whether `atom` is set in a 6-word (384-bit) bitset table.
fn in_set(bits &List[UInt64], atom Int) Bool {
	if atom < 0 { return false }

	word := (atom / 64).to_uint64() or 0
	if word >= bits.length() { return false }

	return ((bits[word] >> (atom % 64)) & 1) != 0
}

SPECIAL_ATOMS List[UInt64] := [
	0x400181bc98170100, 0xd0927fe08b94648, 0x1a680028212c100, 0x0, 0x320000024300000,
	0x22083bfa14004
]
IMPLIED_END_ATOMS List[UInt64] := [
	0x4000000000000000, 0x4000, 0x4000, 0x0, 0x701000150000, 0x0
]
SCOPE_STOP_ATOMS List[UInt64] := [
	0x8000010000, 0x8000000000000, 0x80000002000000, 0x0, 0x0, 0x13200000
]
BREAKOUT_ATOMS List[UInt64] := [
	0x4000411d04000000, 0x42103f80001c600, 0x101000280024000, 0x0, 0x8001800020100000,
	0x8c80022b010
]

export fn is_heading(atom Int) Bool {
	return atom >= A_H1 and atom <= A_H6
}

export fn stop_atom(ns, atom Int) Bool {
	if ns == NS_HTML { return is_scope_stop(atom) }
	if ns == NS_MATH { return is_math_stop(atom) }

	return is_svg_stop(atom)
}

export fn tag_matches(a, m1, m2, m3 Int) Bool {
	if a == m1 or a == m2 or a == m3 { return true }
	return m1 == -2 and is_heading(a)
}

// HTML special elements (by atom).
export fn is_special_atom(atom Int) Bool {
	return in_set(SPECIAL_ATOMS, atom)
}

// Elements whose end tags are implied.
export fn is_implied_end(atom Int) Bool {
	return in_set(IMPLIED_END_ATOMS, atom)
}

// HTML default-scope boundaries.
fn is_scope_stop(atom Int) Bool {
	return in_set(SCOPE_STOP_ATOMS, atom)
}

// MathML default-scope boundaries.
export fn is_math_stop(atom Int) Bool {
	return atom == A_ANNOTATION_XML or is_math_text_atom(atom)
}

// SVG default-scope boundaries.
export fn is_svg_stop(atom Int) Bool {
	return atom == 66 or atom == 89 or atom == 351
}

// Table, section and row elements.
export fn is_table_context(atom Int) Bool {
	return (atom == 341 or atom == 343 or atom == 347 or atom == 349 or atom == 352)
}

// Tags that leave foreign content.
export fn is_breakout_atom(atom Int) Bool {
	return in_set(BREAKOUT_ATOMS, atom)
}

// MathML text integration points.
export fn is_math_text_atom(atom Int) Bool {
	return atom == 165 or (atom >= 168 and atom <= 171)
}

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
export RAW_PLAINTEXT := 5
export RAW_SCRIPT := 6
export RAW_TEXTAREA := 8
export RAW_TITLE := 9
// Scopes for element searches.
export SCOPE_DEFAULT := 0
export SCOPE_LIST_ITEM := 1
export SCOPE_BUTTON := 2
export SCOPE_TABLE := 3
export SCOPE_TABLE_ROW := 4
export SCOPE_TABLE_BODY := 5
export SCOPE_SELECT := 6
// Script data tokenizer states (`SC_ESCAPED` and `SC_DOUBLE_ESCAPED` each span +0..+3).
export SC_DATA := 0
export SC_LESS_THAN := 1
export SC_END_TAG_OPEN := 2
export SC_ESCAPE_START := 3
export SC_ESCAPE_START_DASH := 4
export SC_ESCAPED := 5
export SC_ESCAPED_DASH_DASH := 7
export SC_ESCAPED_LESS_THAN := 8
export SC_ESCAPED_END_TAG_OPEN := 9
export SC_DOUBLE_ESCAPE_START := 10
export SC_DOUBLE_ESCAPED := 11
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
export S_BUTTON := 12
export S_ANCHOR := 13
export S_FORMATTING := 14
export S_NOBR := 15
export S_APPLET := 16
export S_TABLE := 17
export S_VOID_REOPEN := 18
S_VOID := 19
export S_HR := 20
export S_IMAGE := 21
export S_XMP := 23
export S_IFRAME := 24
S_NOEMBED := 25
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
	0, 28, 0, 28, 0, 5, 19, 0, 0, 0, 0, 5, 0, 0, 7, 0, 0, 0, 0, 0, 0, 29, 0, 0, 0, 0, 0,
	0, 0, 30, 30, 29, 0, 14, 0, 0, 0, 0, 2, 0, 5, 5, 27, 0, 0, 0, 0, 0, 14, 0, 0, 19, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 14, 14, 2, 0, 5, 0, 31, 0, 0, 17, 0, 32, 32, 2, 24, 32, 32,
	32, 0, 2, 32, 19, 0, 14, 0, 0, 14, 5, 0, 0, 0, 0, 0, 18, 0, 0, 0, 23
]

// In-body start-tag rule for an atom, as one of the `S_*` constants (0 for none).
export fn body_start_class(atom Int) Int {
	return START_CLASSES.get_or(atom.to_uint64() or 0, 0)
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
	return END_CLASSES.get_or(atom.to_uint64() or 0, 0)
}

export fn is_space(c Int) Bool {
	return c == 32 or c == 10 or c == 13 or c == 9 or c == 12
}

// The text of `src[start, end)` with ASCII capitals lower-cased (other scalars
// unchanged).
export fn lowered_text(src &Bytes, start, end UInt) String {
	return (src.view(start, end).decode_utf8() or "").ascii_lower()
}

// Line breaks are normalized to LF.
export fn convert_newlines(text String) String {
	if not text.contains("\r") { return text }
	return text.replace("\r\n", "\n").replace("\r", "\n")
}

// The first byte that is not HTML whitespace, or the length of the text.
export fn trim_left_len(text &String) UInt {
	b := text.view_bytes()
	var i UInt = 0
	while i < b.length() and is_space(b.get(i).to_int()) {
		i += 1
	}
	return i
}

// Removes a leading CR, then a leading LF, from `text` (each only if present).
export fn strip_leading_newline(text &String) String {
	d := text.cut_prefix("\r") or text
	return (d.cut_prefix("\n") or d).clone()
}

// Whether the text has no scalar other than HTML whitespace.
export fn is_blank(text &String) Bool {
	return trim_left_len(text) == text.length()
}

// Attribute names that the foreign-content rules adjust into a namespace.
FOREIGN_ATTRIBUTES := [
	"xlink:actuate", "xlink:arcrole", "xlink:href", "xlink:role", "xlink:show",
	"xlink:title", "xlink:type", "xml:base", "xml:lang", "xml:space", "xmlns:xlink"
]

export fn is_foreign_attribute(key &String) Bool {
	return FOREIGN_ATTRIBUTES.contains(key)
}

export QUIRKY_IDS := [
	"+//silmaril//dtd html pro v0r11 19970101//",
	"-//advasoft ltd//dtd html 3.0 aswedit + extensions//",
	"-//as//dtd html 3.0 aswedit + extensions//", "-//ietf//dtd html 2.0 level 1//",
	"-//ietf//dtd html 2.0 level 2//", "-//ietf//dtd html 2.0 strict level 1//",
	"-//ietf//dtd html 2.0 strict level 2//", "-//ietf//dtd html 2.0 strict//",
	"-//ietf//dtd html 2.0//", "-//ietf//dtd html 2.1e//", "-//ietf//dtd html 3.0//",
	"-//ietf//dtd html 3.2 final//", "-//ietf//dtd html 3.2//", "-//ietf//dtd html 3//",
	"-//ietf//dtd html level 0//", "-//ietf//dtd html level 1//",
	"-//ietf//dtd html level 2//", "-//ietf//dtd html level 3//",
	"-//ietf//dtd html strict level 0//", "-//ietf//dtd html strict level 1//",
	"-//ietf//dtd html strict level 2//", "-//ietf//dtd html strict level 3//",
	"-//ietf//dtd html strict//", "-//ietf//dtd html//",
	"-//metrius//dtd metrius presentational//",
	"-//microsoft//dtd internet explorer 2.0 html strict//",
	"-//microsoft//dtd internet explorer 2.0 html//",
	"-//microsoft//dtd internet explorer 2.0 tables//",
	"-//microsoft//dtd internet explorer 3.0 html strict//",
	"-//microsoft//dtd internet explorer 3.0 html//",
	"-//microsoft//dtd internet explorer 3.0 tables//",
	"-//netscape comm. corp.//dtd html//", "-//netscape comm. corp.//dtd strict html//",
	"-//o'reilly and associates//dtd html 2.0//",
	"-//o'reilly and associates//dtd html extended 1.0//",
	"-//o'reilly and associates//dtd html extended relaxed 1.0//",
	"-//softquad software//dtd hotmetal pro 6.0::19990601::extensions to html 4.0//",
	"-//softquad//dtd hotmetal pro 4.0::19971010::extensions to html 4.0//",
	"-//spyglass//dtd html 2.0 extended//",
	"-//sq//dtd html 2.0 hotmetal + extensions//",
	"-//sun microsystems corp.//dtd hotjava html//",
	"-//sun microsystems corp.//dtd hotjava strict html//",
	"-//w3c//dtd html 3 1995-03-24//", "-//w3c//dtd html 3.2 draft//",
	"-//w3c//dtd html 3.2 final//", "-//w3c//dtd html 3.2//",
	"-//w3c//dtd html 3.2s draft//", "-//w3c//dtd html 4.0 frameset//",
	"-//w3c//dtd html 4.0 transitional//", "-//w3c//dtd html experimental 19960712//",
	"-//w3c//dtd html experimental 970421//", "-//w3c//dtd w3 html//",
	"-//w3o//dtd w3 html 3.0//", "-//webtechs//dtd mozilla html 2.0//",
	"-//webtechs//dtd mozilla html//"
]

// Lower-cases each scalar with its single-scalar mapping.
export fn lower_scalars(text &String) String {
	var out = ""

	for c in text.chars() {
		lowered := c.lower()

		if lowered.scalar_length() == 1 {
			out += lowered
		} else if c == "\u{130}" {
			out += "i"
		} else {
			out += c
		}
	}

	return out
}

// Whether `pos` is the start of a UTF-8 scalar (or the end) in `b`.
export fn valid_boundary(b &Bytes, pos UInt) Bool {
	if pos >= b.length() { return true }
	return b.get(pos) < 128 or b.get(pos) >= 192
}

// SVG element names that keep mixed case, keyed by their lower-case form.
SVG_TAGS := {
	"altglyph": "altGlyph", "altglyphdef": "altGlyphDef",
	"altglyphitem": "altGlyphItem", "animatecolor": "animateColor",
	"animatemotion": "animateMotion", "animatetransform": "animateTransform",
	"clippath": "clipPath", "feblend": "feBlend", "fecolormatrix": "feColorMatrix",
	"fecomponenttransfer": "feComponentTransfer", "fecomposite": "feComposite",
	"feconvolvematrix": "feConvolveMatrix", "fediffuselighting": "feDiffuseLighting",
	"fedisplacementmap": "feDisplacementMap", "fedistantlight": "feDistantLight",
	"feflood": "feFlood", "fefunca": "feFuncA", "fefuncb": "feFuncB",
	"fefuncg": "feFuncG", "fefuncr": "feFuncR", "fegaussianblur": "feGaussianBlur",
	"feimage": "feImage", "femerge": "feMerge", "femergenode": "feMergeNode",
	"femorphology": "feMorphology", "feoffset": "feOffset",
	"fepointlight": "fePointLight", "fespecularlighting": "feSpecularLighting",
	"fespotlight": "feSpotLight", "fetile": "feTile", "feturbulence": "feTurbulence",
	"foreignobject": "foreignObject", "glyphref": "glyphRef",
	"lineargradient": "linearGradient", "radialgradient": "radialGradient",
	"textpath": "textPath"
}

export fn svg_tag(name &String) String {
	return (SVG_TAGS.get(name) or "").clone()
}

// SVG attribute names that keep mixed case, keyed by their lower-case form.
SVG_ATTRIBUTES := {
	"attributename": "attributeName", "attributetype": "attributeType",
	"basefrequency": "baseFrequency", "baseprofile": "baseProfile",
	"calcmode": "calcMode", "clippathunits": "clipPathUnits",
	"diffuseconstant": "diffuseConstant", "edgemode": "edgeMode",
	"filterunits": "filterUnits", "glyphref": "glyphRef",
	"gradienttransform": "gradientTransform", "gradientunits": "gradientUnits",
	"kernelmatrix": "kernelMatrix", "kernelunitlength": "kernelUnitLength",
	"keypoints": "keyPoints", "keysplines": "keySplines", "keytimes": "keyTimes",
	"lengthadjust": "lengthAdjust", "limitingconeangle": "limitingConeAngle",
	"markerheight": "markerHeight", "markerunits": "markerUnits",
	"markerwidth": "markerWidth", "maskcontentunits": "maskContentUnits",
	"maskunits": "maskUnits", "numoctaves": "numOctaves", "pathlength": "pathLength",
	"patterncontentunits": "patternContentUnits",
	"patterntransform": "patternTransform", "patternunits": "patternUnits",
	"pointsatx": "pointsAtX", "pointsaty": "pointsAtY", "pointsatz": "pointsAtZ",
	"preservealpha": "preserveAlpha", "preserveaspectratio": "preserveAspectRatio",
	"primitiveunits": "primitiveUnits", "refx": "refX", "refy": "refY",
	"repeatcount": "repeatCount", "repeatdur": "repeatDur",
	"requiredextensions": "requiredExtensions", "requiredfeatures": "requiredFeatures",
	"specularconstant": "specularConstant", "specularexponent": "specularExponent",
	"spreadmethod": "spreadMethod", "startoffset": "startOffset",
	"stddeviation": "stdDeviation", "stitchtiles": "stitchTiles",
	"surfacescale": "surfaceScale", "systemlanguage": "systemLanguage",
	"tablevalues": "tableValues", "targetx": "targetX", "targety": "targetY",
	"textlength": "textLength", "viewbox": "viewBox", "viewtarget": "viewTarget",
	"xchannelselector": "xChannelSelector", "ychannelselector": "yChannelSelector",
	"zoomandpan": "zoomAndPan"
}

export fn svg_attribute(name &String) String {
	return (SVG_ATTRIBUTES.get(name) or "").clone()
}
