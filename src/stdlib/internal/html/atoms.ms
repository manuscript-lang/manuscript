import (
	Bytes from "@std/bytes.ms",

	LONG_SLOT_IDS,
	LONG_SLOT_KEYS,
	SHORT_SLOT_IDS,
	SHORT_SLOT_KEYS from "@std/internal/html/atoms_data.ms",
	bytes_equal_fold from "@std/internal/html/text.ms",
	ascii_lower from "@std/internal/text/ascii.ms",
)

// The atom of the lower-cased name `src[start, end)`, or 0 when it is not a known tag
// name.
export fn atom_of_range(src &Bytes, start, end UInt) Int {
	length := end - start
	if length == 0 { return 0 }

	if length <= 6 {
		var key = length.to_int() or 0
		for i in start..end {
			key = key * 256 + ascii_lower(src.get(i).to_int())
		}
		return atom_short(key)
	}

	var hash = 5381
	for i in start..end {
		hash = (hash * 33 + ascii_lower(src.get(i).to_int())) % 281474976710656
	}

	candidate := atom_long(hash)
	if candidate == 0 { return 0 }
	if (
		bytes_equal_fold(src, start, atom_name(candidate).view_bytes())
		and length == atom_name(candidate).length()
	) {
		return candidate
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
export A_FOREIGNOBJECT := 89
export A_FORM := 91
export A_FRAME := 97
export A_FRAMESET := 98
export A_H1 := 99
export A_H6 := 104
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
export ATOM_NAMES := [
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
	if atom <= 0 { return "" }

	at := atom.to_uint64()
	if at == null or at >= ATOM_NAMES.length() { return "" }

	return ATOM_NAMES[at].clone()
}

// The atom stored for `key` in an open-addressing table: linear probing from
// `key % size`, with key 0 marking an empty slot. Returns 0 when absent.
fn lookup(keys, ids &List[Int], key Int) Int {
	size := keys.length()
	var at UInt = (key.to_uint64() or 0) % size

	while true {
		probe := keys[at]
		if probe == key { return ids[at] }
		if probe == 0 { return 0 }

		at = if at + 1 == size { 0 } else { at + 1 }
	}
}

// The atom of a lower-case name of at most six bytes, packed as length then bytes, or
// 0.
export fn atom_short(key Int) Int {
	return lookup(SHORT_SLOT_KEYS, SHORT_SLOT_IDS, key)
}

// The atom whose name hashes to `hash`, or 0; the caller verifies the name.
export fn atom_long(hash Int) Int {
	return lookup(LONG_SLOT_KEYS, LONG_SLOT_IDS, hash)
}
