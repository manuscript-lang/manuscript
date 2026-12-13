import (
	Bytes from "@std/bytes.ms",

	ascii_lower, ascii_lower_text from "@std/internal/text/ascii.ms",
)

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

export fn is_space(c Int) Bool {
	return c == 32 or c == 10 or c == 13 or c == 9 or c == 12
}

// Whether the bytes of `data` at `at` equal the lower-case `name`, ignoring ASCII case.
export fn bytes_equal_fold(data &Bytes, at UInt, name &Bytes) Bool {
	for i in 0..name.length() {
		if ascii_lower(data.get(at + i).to_int()) != name.get(i).to_int() {
			return false
		}
	}
	return true
}

// Whether `src[start, end)` has a byte that is an ASCII capital or at least 128.
fn needs_ascii_lowering(src &Bytes, start, end UInt) Bool {
	for i in start..end {
		b := src.get(i).to_int()
		if (b >= 65 and b <= 90) or b >= 128 { return true }
	}

	return false
}

// The text of `src[start, end)` with ASCII capitals lower-cased (other scalars
// unchanged).
export fn lowered_text(src &Bytes, start, end UInt) String {
	text := src.view(start, end).decode_utf8() or ""
	if not needs_ascii_lowering(src, start, end) { return text }

	return ascii_lower_text(text)
}

// Line breaks are normalized to LF.
export fn convert_newlines(text String) String {
	if not text.contains("\r") { return text }
	return text.replace("\r\n", "\n").replace("\r", "\n")
}

// Equality ignoring ASCII case.
export fn ascii_equal_fold(a, b &String) Bool {
	ab := a.view_bytes()
	bb := b.view_bytes()
	if ab.length() != bb.length() { return false }

	for i in 0..ab.length() {
		if ascii_lower(ab.get(i).to_int()) != ascii_lower(bb.get(i).to_int()) {
			return false
		}
	}
	return true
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
	var d = text.clone()
	if d.starts_with("\r") {
		d = d.view(1, d.length()).clone()
	}
	if d.starts_with("\n") { d = d.view(1, d.length()).clone() }
	return d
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
	return b.get(pos).to_int() < 128 or b.get(pos).to_int() >= 192
}

// SVG element names that keep mixed case, keyed by their lower-case form.
export SVG_TAGS := {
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
	return (SVG_TAGS.get(name) or "")
}

// SVG attribute names that keep mixed case, keyed by their lower-case form.
export SVG_ATTRIBUTES := {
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
	return (SVG_ATTRIBUTES.get(name) or "")
}
