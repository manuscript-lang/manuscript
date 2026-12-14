import (
	Bytes from "@std/bytes.ms",

	NS_HTML, NS_MATH from "@std/internal/html/text.ms",
	ascii_lower from "@std/internal/text/ascii.ms",
)

// Compares lower-cased `src[start, end)` against `name` (<0, 0, >0).
fn compare_fold(src &Bytes, start, end UInt, name &Bytes) Int {
	len := end - start
	n := name.length()
	limit := if len < n { len } else { n }

	for i in 0..limit {
		a := ascii_lower(src.get(start + i).to_int())
		b := name.get(i).to_int()
		if a != b { return a - b }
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
