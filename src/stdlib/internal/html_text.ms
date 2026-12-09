import Bytes from "@std/bytes.ms"

export fn is_space(c Int) Bool {
	return c == 32 or c == 10 or c == 13 or c == 9 or c == 12
}

export fn is_alpha(c Int) Bool {
	return (c >= 97 and c <= 122) or (c >= 65 and c <= 90)
}

// The numeric value of `c` lower-cased when it is an ASCII capital.
export fn lower_byte(c Int) Int {
	if c >= 65 and c <= 90 { return c + 32 }
	return c
}

// Whether the bytes of `data` at `at` equal the lower-case `name`, ignoring ASCII case.
export fn bytes_equal_fold(data Bytes, at UInt, name Bytes) Bool {
	for i in 0..name.length() {
		if lower_byte(data.get(at + i).to_int()) != name.get(i).to_int() {
			return false
		}
	}
	return true
}

// Whether `src[start, end)` has a byte that is an ASCII capital or at least 128.
export fn needs_ascii_lowering(src Bytes, start, end UInt) Bool {
	for i in start..end {
		b := src.get(i).to_int()
		if (b >= 65 and b <= 90) or b >= 128 { return true }
	}

	return false
}

// The text of `src[start, end)` with ASCII capitals lower-cased (other scalars
// unchanged).
export fn lowered_text(src Bytes, start, end UInt) String {
	text := src.decode_utf8_range(start, end) or ""
	if not needs_ascii_lowering(src, start, end) { return text }

	var out = ""

	for c in text.chars() {
		code := c.scalar_at(0)

		if code >= 65 and code <= 90 {
			out += c.lower()
		} else {
			out += c
		}
	}

	return out
}

// Line breaks are normalized to LF.
export fn convert_newlines(text String) String {
	if not text.contains("\r") { return text.clone() }
	return text.replace("\r\n", "\n").replace("\r", "\n")
}

// Equality ignoring ASCII case.
export fn ascii_equal_fold(a, b String) Bool {
	ab := a.view_bytes()
	bb := b.view_bytes()
	if ab.length() != bb.length() { return false }

	for i in 0..ab.length() {
		if lower_byte(ab.get(i).to_int()) != lower_byte(bb.get(i).to_int()) {
			return false
		}
	}
	return true
}

// The first byte that is not HTML whitespace, or the length of the text.
export fn trim_left_len(text String) UInt {
	b := text.view_bytes()
	var i UInt = 0
	while i < b.length() and is_space(b.get(i).to_int()) {
		i += 1
	}
	return i
}

// Removes a leading CR, then a leading LF, from `text` (each only if present).
export fn strip_leading_newline(text String) String {
	var d = text.clone()
	if d.starts_with("\r") {
		d = d.view(1, d.length()).clone()
	}
	if d.starts_with("\n") { d = d.view(1, d.length()).clone() }
	return d
}

// Whether the text has no scalar other than HTML whitespace.
export fn is_blank(text String) Bool {
	return trim_left_len(text) == text.length()
}

// Attribute names that the foreign-content rules adjust into a namespace.
FOREIGN_ATTRIBUTES := [
	"xlink:actuate", "xlink:arcrole", "xlink:href", "xlink:role", "xlink:show",
	"xlink:title", "xlink:type", "xml:base", "xml:lang", "xml:space", "xmlns:xlink"
]

export fn is_foreign_attribute(key String) Bool {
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

// Lower-cases each scalar with its single-scalar mapping, as Go's `strings.ToLower`
// does.
export fn go_lower(text String) String {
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

export fn is_html_whitespace(b Int) Bool {
	return is_space(b)
}

// Whether `pos` is the start of a UTF-8 scalar (or the end) in `b`.
export fn valid_boundary(b Bytes, pos UInt) Bool {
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

export fn svg_tag(name String) String {
	return (SVG_TAGS.get(name) or "").clone()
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

export fn svg_attribute(name String) String {
	return (SVG_ATTRIBUTES.get(name) or "").clone()
}
