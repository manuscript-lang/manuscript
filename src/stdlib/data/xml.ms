import xml_parse_root from "@std/internal/xml.ms"

/*
XML documents as a tree of elements, text and comments, parsed and written in Manuscript.
`parse` accepts well-formed XML 1.0 without DTD processing, and `stringify` writes a tree
back with escaping.

A DOCTYPE is read only far enough to find its end (its name, external identifier and the
extent of an internal subset) and is then dropped. Its declarations are neither checked nor
applied, an external subset is never fetched, and no entity a DTD defines is ever expanded.
Only the five predefined entities and numeric character references resolve, so any other
`&name;` is an error.

The input is text: decode UTF-16 and other encodings before parsing. Names keep their
prefix as written (`svg:rect`); namespaces are not resolved.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import parse from "@std/data/xml.ms"
doc := parse("<feed><item id=\"1\">Hi &amp; bye</item></feed>")?
item := doc.find("item")
if item != null {
    print(item.attribute("id") or "")   // "1"
    print(item.text())                  // "Hi & bye"
}
```
*/

// An XML attribute with its decoded value.
export type XmlAttribute {
	// Attribute name as written, including any prefix.
	name String
	// Attribute value with references decoded.
	value String
}

// A node of a parsed XML tree.
export enum XmlNode {
	// An element with its attributes in source order and its child nodes.
	XmlElement(
		// Tag name as written, including any prefix.
		name String,
		// Attributes in source order.
		attributes List[XmlAttribute],
		// Child elements, text and comments in document order.
		children List[XmlNode]
	)
	// Character data with references decoded; CDATA sections become text.
	XmlText(
		// Text with entity and character references decoded.
		text String
	)
	// A comment, without the delimiters.
	XmlComment(
		// Comment contents exactly as written between the delimiters.
		text String
	)
}

// The tag name of an element, or empty text for text and comments.
fn XmlNode.tag() String {
	return match self {
		XmlElement(name, _, _) => name.clone()
		_ => ""
	}
}

// Returns the value of the attribute `name` as a view, or null when it is absent or
// the node is not an element.
fn hold XmlNode.attribute(name &String) &String? {
	match self {
		XmlElement(_, attributes, _) => {
			var i UInt = 0

			while i < attributes.length() {
				if attributes[i].name == name { return attributes[i].value }

				i += 1
			}

			return null
		}
		_ => return null
	}
}

// Returns the child nodes of an element, or an empty list. The result is an owned
// copy.
fn XmlNode.children() List[XmlNode] {
	return match self {
		XmlElement(_, _, children) => children.clone()
		_ => List[XmlNode]()
	}
}

// Returns all descendant text joined in document order, without comments.
fn XmlNode.text() String {
	var out = ""
	collect_text(self, out)
	return out
}

// Returns the first direct child element named `name` as a view, or null.
fn hold XmlNode.find(name &String) &XmlNode? {
	match self {
		XmlElement(_, _, children) => {
			var i UInt = 0

			while i < children.length() {
				if is_element_named(children[i], name) { return children[i] }

				i += 1
			}

			return null
		}
		_ => return null
	}
}

// Returns every direct child element named `name`, in order.
fn XmlNode.find_all(name &String) List[XmlNode] {
	var out = List[XmlNode]()

	match self {
		XmlElement(_, _, children) => {
			for child in children {
				if is_element_named(child, name) { out.append(child.clone()) }
			}
		}
		_ => void
	}

	return out
}

fn is_element_named(node &XmlNode, name &String) Bool {
	return match node {
		XmlElement(tag, _, _) => tag == name
		_ => false
	}
}

fn collect_text(node &XmlNode, var out &String) Void {
	match node {
		XmlText(text) => out += text
		XmlElement(_, _, children) => {
			for child in children {
				collect_text(child, out)
			}
		}
		_ => return
	}
}

/*
Parses a document with a single root element and returns that element.
When `max_depth` is set, it bounds element nesting; deeper input returns `EOVERFLOW`, and a
`max_depth` of zero or less returns `EINVAL`. `null` imposes no depth limit.
A document with several roots, text outside the root, or any syntax error returns `EBADMSG`.
Its message reads `XML <line>:<column>: <reason>`, and `details` holds `line`, `column` and
`reason`, counted in scalars after line ends are normalized.
An XML declaration is allowed only at the start, after an optional BOM. Its encoding
name is checked for valid syntax; the String input has already been decoded.
*/
export fn parse(text &String, max_depth UInt?) XmlNode! {
	return xml_parse_root(text, max_depth)
}

// Escapes `&`, `<`, `>` and carriage return for text content; a raw `\r` would read
// back as `\n`.
export fn escape_text(text &String) String {
	return text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace(
		"\r", "&#13;"
	)
}

// Escapes text for a double-quoted attribute value.
export fn escape_attribute(text &String) String {
	return escape_text(text).replace("\"", "&quot;").replace("\n", "&#10;").replace(
		"\t", "&#9;"
	)
}

// Writes a node as XML. A non-empty `indent` (such as two spaces) puts each element on
// its own line, except elements holding text, which stay on one line. An element with
// no children is self-closing.
export fn stringify(node &XmlNode, indent &String = "") String {
	var out = ""
	write(node, indent, 0, out)
	return out
}

fn write_open(var out &String, pad, name &String, attributes &List[XmlAttribute]) Void {
	out += f"{pad}<{name}"
	for attribute in attributes {
		out += f" {attribute.name}=\"{escape_attribute(attribute.value)}\""
	}
}

// Children written without indentation, on one line with their element.
fn write_inline(var out &String, name, newline &String, children &List[XmlNode]) Void {
	out += ">"
	for child in children { write(child, "", 0, out) }
	out += f"</{name}>{newline}"
}

fn write(node &XmlNode, indent &String, level UInt, var out &String) Void {
	pad := if indent.is_empty() {
		""
	} else {
		indent.repeat(level)
	}
	newline := if indent.is_empty() { "" } else { "\n" }

	match node {
		XmlText(text) => out += escape_text(text)
		XmlComment(text) => out += f"{pad}<!--{text}-->{newline}"
		XmlElement(name, attributes, children) => {
			write_open(out, pad, name, attributes)

			if children.is_empty() {
				out += f"/>{newline}"
			} else if (
				indent.is_empty() or children.any(child => is_nonempty_text(child))
			) {
				write_inline(out, name, newline, children)
			} else {
				out += f">{newline}"
				for child in children { write(child, indent, level + 1, out) }
				out += f"{pad}</{name}>{newline}"
			}
		}
	}
}

fn is_nonempty_text(node &XmlNode) Bool {
	return match node {
		XmlText(value) => not value.is_empty()
		_ => false
	}
}
