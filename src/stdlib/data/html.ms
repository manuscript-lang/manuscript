import (
	decode_references, escape_text from "@std/internal/html/entities.ms",
	NONE, Parser, html_build_tree, html_limit_error,
	tag_name from "@std/internal/html/parser.ms",
	K_COMMENT, K_DOCTYPE, K_ELEMENT, K_TEXT, NS_MATH,
	NS_SVG from "@std/internal/html/text.ms",
	I64_MAX, within from "@std/internal/runtime/errors.ms",
)

/*
Parses HTML into a normalized tree of documents, elements, text, comments and doctypes, and
escapes or unescapes text for HTML. `parse` follows the HTML5 tree-construction rules, so
any input produces a tree: a missing `html`, `head` or `body` element is added and
misnested tags are repaired, as in a browser. Invalid input is not an error, only a limit
or option violation is. Use `escape` before putting text in markup and `unescape` to read
character references back.
*/

// Limits for `parse` on input bytes, tree depth and node count. A field set to null
// adds no limit. The defaults are a depth of 10,000 and 1,000,000 nodes, with no limit
// on input bytes. A negative limit returns `EINVAL`, and input that exceeds a limit
// returns `EOVERFLOW`.
export type HtmlOptions {
	// Maximum UTF-8 input bytes before parsing; null adds no input-size budget.
	max_bytes UInt?
	// Maximum normalized node depth; the document is depth zero and direct children
	// depth one.
	max_depth UInt? = 10000
	// Maximum returned nodes, including document/text/comment/doctype and implied
	// element nodes.
	max_nodes UInt? = 1000000
}

// An HTML attribute with its name, namespace and decoded value.
export type HtmlAttribute {
	// Attribute name after HTML parsing and normalization.
	name String
	// Attribute namespace prefix, or empty text for an unqualified attribute.
	namespace String
	// Decoded attribute contents, with character references resolved.
	value String
}

// A parsed HTML document tree with document, element, text, comment, and doctype nodes.
export enum HtmlNode {
	// Root document node, including any elements implied by HTML tree normalization.
	Document(
		// Direct child nodes in normalized document order.
		children List[HtmlNode]
	)
	// An element with normalized attributes and its ordered child nodes.
	Element(
		// Local element tag name produced by the HTML parser.
		tag String,
		// Element namespace, `svg` or `math`, or empty text for ordinary HTML.
		namespace String,
		// Attributes in parser order, with decoded values and namespace information.
		attributes List[HtmlAttribute],
		// Direct child nodes in normalized tree order.
		children List[HtmlNode]
	)
	// Text node contents after HTML entity decoding and tree normalization.
	Text(
		// Unicode text belonging to this node, without surrounding markup.
		text String
	)
	// An HTML comment retained as a node rather than element text.
	Comment(
		// Comment contents without the opening and closing comment delimiters.
		text String
	)
	// A document-type declaration retained from the parsed HTML.
	Doctype(
		// Doctype name as normalized by the parser.
		name String,
		// Public identifier, or empty text when no public identifier is present.
		public_id String,
		// System identifier, or empty text when no system identifier is present.
		system_id String
	)
}

// Escapes text for insertion into an HTML text or quoted attribute context.
export fn escape(text &String) String {
	return escape_text(text)
}

// Decodes HTML5 named and numeric character references in text context, once. A
// recognized reference may omit its semicolon; unrecognized text stays literal. Invalid
// numeric references become U+FFFD. It does not parse markup or normalize text.
export fn unescape(text &String) String {
	return decode_references(text, false, true)
}

// Parses HTML into a normalized tree and applies the limits in `options`. The result is
// the `Document` node.
export fn parse(text &String, options &HtmlOptions = HtmlOptions()) HtmlNode! {
	if not within(text.length(), options.max_bytes) { return error(html_limit_error()) }

	p := html_build_tree(
		text.to_bytes(), options.max_depth or I64_MAX, options.max_nodes or I64_MAX
	)?
	return ok(node(p, 1))
}

// The namespace name of an element node: `svg`, `math`, or empty text for HTML.
fn namespace_name(p &Parser, id UInt) String {
	if p.nodes[id].ns == NS_MATH { return "math" }
	if p.nodes[id].ns == NS_SVG { return "svg" }

	return ""
}

// Copies a doctype node, reading its identifiers from its attributes.
fn doctype_node(p &Parser, id UInt) HtmlNode {
	var public_id = ""
	var system_id = ""

	for attr in p.nodes[id].attrs {
		if attr.key == "public" { public_id = attr.value.clone() }
		if attr.key == "system" { system_id = attr.value.clone() }
	}

	return HtmlNode.Doctype(p.nodes[id].data.clone(), public_id, system_id)
}

type BuildFrame {
	id, next_child UInt
	children List[HtmlNode]
}

fn leaf_node(p &Parser, id UInt) HtmlNode? {
	kind := p.nodes[id].kind
	if kind == K_TEXT { return HtmlNode.Text(p.nodes[id].data.clone()) }
	if kind == K_COMMENT { return HtmlNode.Comment(p.nodes[id].data.clone()) }
	if kind == K_DOCTYPE { return doctype_node(p, id) }

	return null
}

fn finish_frame(p &Parser, frame BuildFrame) HtmlNode {
	if p.nodes[frame.id].kind == K_ELEMENT {
		return HtmlNode.Element(
			tag_name(p, frame.id), namespace_name(p, frame.id), attributes(p, frame.id),
			frame.children
		)
	}
	return HtmlNode.Document(frame.children)
}

// Copies node `root`, and everything under it, into an `HtmlNode` iteratively.
fn node(p &Parser, root UInt) HtmlNode {
	leaf := leaf_node(p, root)
	if leaf != null { return leaf }

	var stack List[BuildFrame] = [
		BuildFrame(id: root, next_child: p.nodes[root].first, children: [])
	]

	while not stack.is_empty() {
		top_i := stack.length() - 1
		child := stack[top_i].next_child

		if child != NONE {
			stack[top_i].next_child = p.nodes[child].next

			child_leaf := leaf_node(p, child)

			if child_leaf != null {
				stack[top_i].children.append(child_leaf)
			} else {
				stack.append(BuildFrame(
					id: child, next_child: p.nodes[child].first, children: []
				))
			}

			continue
		}

		frame := stack.pop()
		if frame == null { break }

		built := finish_frame(p, frame)
		if stack.is_empty() { return built }

		stack[stack.length() - 1].children.append(built)
	}

	return HtmlNode.Document([])
}

fn attributes(p &Parser, id UInt) List[HtmlAttribute] {
	return p.nodes[id].attrs.map(
		attr => HtmlAttribute(
			name: attr.key.clone(), namespace: attr.ns.clone(),
			value: attr.value.clone()
		)
	)
}
