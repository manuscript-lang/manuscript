// conform: tags=promises,cancellation,testing,tier-io
// conform: phase=test
// Regression tests for Round 21 Batch B:
// 1. wait_first returns ETIMEDOUT instead of indexing promises[-1] under read_limit / defer_at
// 2. wait_all with foreign promises returns ETIMEDOUT instead of busy-spinning in poll_rest
// 3. HTML5 parser only enters raw-text/RCDATA/plaintext when tree construction enters raw text
import (
	Placement, Promise, PromiseOptions, complete, deferred, promise, wait_all,
	wait_first from "@std/concurrency/promise.ms",
	HtmlNode, parse from "@std/data/html.ms",
	ReadStream, pipe from "@std/io/io.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	milliseconds, sleep from "@std/time.ms",
)

type WaitFirstSource { }

fn var WaitFirstSource.next() Int?! {
	p1 := promise(
		() => {
			void sleep(milliseconds(200)).wait()
			return ok(1)
		}
	)

	p2 := promise(
		() => {
			void sleep(milliseconds(200)).wait()
			return ok(2)
		}
	)

	value := wait_first([p1, p2])?
	return ok(value)
}

fn move WaitFirstSource.close() Void! {
	return ok(void)
}

type WaitAllForeignSource {
	pending List[Promise[Int]]
}

fn var WaitAllForeignSource.next() Int?! {
	var list List[Promise[Int]] = []

	while not self.pending.is_empty() {
		item := self.pending.pop()
		if item != null { list.append(item) }
	}

	values := wait_all(list)?
	return ok(values[0] + values[1])
}

fn move WaitAllForeignSource.close() Void! {
	return ok(void)
}

test "wait_first under timed ReadStream returns ETIMEDOUT instead of faulting" {
	var stream = ReadStream[Int](WaitFirstSource())
	res := stream.next(timeout: milliseconds(15))
	expect_true(res.is_error())?
	expect_equal(res.err().kind, "ETIMEDOUT")?
}

test "wait_first inside deferred promise with timeout returns ETIMEDOUT" {
	p := deferred[Int](
		id => {
			p1 := promise(
				() => {
					void sleep(milliseconds(200)).wait()
					return ok(10)
				}
			)

			p2 := promise(
				() => {
					void sleep(milliseconds(200)).wait()
					return ok(20)
				}
			)

			complete(id, wait_first([p1, p2]))
		}
	)

	res := p.with(PromiseOptions(timeout: milliseconds(15))).wait()
	expect_true(res.is_error())?
	expect_equal(res.err().kind, "ETIMEDOUT")?
}

test "wait_all with foreign promises under timed ReadStream returns ETIMEDOUT promptly" {
	var ch = pipe[Promise[Int]](2)
	var w = ch.writer()
	var r = ch.reader()
	w.write(
		promise(
			() => {
				void sleep(milliseconds(200)).wait()
				return ok(1)
			}
		)
	)?
	w.write(
		promise(
			() => {
				void sleep(milliseconds(200)).wait()
				return ok(2)
			}
		)
	)?
	w.close()?

	worker := promise(
		() => {
			var pending List[Promise[Int]] = []

			while true {
				item := r.next()?
				if item == null { break } pending.append(item)

			} var stream = ReadStream[Int](WaitAllForeignSource(pending: pending))
			return ok(stream.next(timeout: milliseconds(15)))
		},
		options: PromiseOptions(placement: Placement.Spread),
	)

	res := worker.wait()?
	expect_true(res.is_error())?
	expect_equal(res.err().kind, "ETIMEDOUT")?
}

test "wait_all with foreign promises inside deferred timeout returns ETIMEDOUT" {
	var ch = pipe[Promise[Int]](2)
	var w = ch.writer()
	var r = ch.reader()
	w.write(
		promise(
			() => {
				void sleep(milliseconds(200)).wait()
				return ok(1)
			}
		)
	)?
	w.write(
		promise(
			() => {
				void sleep(milliseconds(200)).wait()
				return ok(2)
			}
		)
	)?
	w.close()?

	worker := promise(
		() => {
			p := deferred[Int](
				id => {
					var pending List[Promise[Int]] = []

					while true {
						match r.next() {
							ok(v) => {
								if v == null { break } pending.append(v)
							} error(_) => break
						} } match wait_all(pending) {
						ok(xs) => complete[Int](id, ok(xs[0] + xs[1]))
						error(e) => complete[Int](id, error(e))
					} }
			)

			return ok(p.with(PromiseOptions(timeout: milliseconds(15))).wait())
		},
		options: PromiseOptions(placement: Placement.Spread),
	)

	res := worker.wait()?
	expect_true(res.is_error())?
	expect_equal(res.err().kind, "ETIMEDOUT")?
}

fn collect_tags(node &HtmlNode, var out &List[String]) Void {
	match node {
		Document(items) => {
			for item in items { collect_tags(item, out) }
		}
		Element(tag, _, _, items) => {
			out.append(tag.clone())
			for item in items { collect_tags(item, out) }
		}
		_ => void
	}
}

fn collect_text(node &HtmlNode) String {
	return match node {
		Text(t) => t.clone()
		Document(items) => join_text(items)
		Element(_, _, _, items) => join_text(items)
		_ => ""
	}
}

fn join_text(items &List[HtmlNode]) String {
	var out = ""
	for item in items { out = f"{out}{collect_text(item)}" }
	return out
}

fn tags_of(html String) List[String]! {
	doc := parse(html)?
	var tags List[String] = []
	collect_tags(doc, tags)
	return ok(tags)
}

test "ignored raw-text and plaintext tags in frameset do not swallow markup" {
	expect_equal(
		tags_of("<frameset><plaintext><frame src=\"a\"></frameset>")?,
		["html", "head", "frameset", "frame"]
	)?
	expect_equal(
		tags_of("<frameset><script><frame src=\"a\"></frameset>")?,
		["html", "head", "frameset", "frame"]
	)?
	expect_equal(
		tags_of("<frameset><style><frame src=\"a\"></frameset>")?,
		["html", "head", "frameset", "frame"]
	)?
	expect_equal(
		tags_of("<frameset><noframes><frame></noframes><frame src=\"b\"></frameset>")?,
		["html", "head", "frameset", "noframes", "frame"]
	)?
}

test "ignored plaintext in template column group does not swallow following elements" {
	expect_equal(
		tags_of("<template><col><plaintext><col></template>")?,
		["html", "head", "template", "col", "col", "body"]
	)?
}

test "active raw-text RCDATA plaintext and SVG title still parse correctly" {
	expect_equal(
		tags_of("<script><b>not a tag</b></script><p>after</p>")?,
		["html", "head", "script", "body", "p"]
	)?
	expect_equal(
		tags_of("<title><i>a &amp; b</i></title><p>ok</p>")?,
		["html", "head", "title", "body", "p"]
	)?
	expect_equal(
		collect_text(parse("<title><i>a &amp; b</i></title>")?), "<i>a & b</i>"
	)?
	expect_equal(
		tags_of("<textarea><span>hi</span></textarea>")?,
		["html", "head", "body", "textarea"]
	)?
	expect_equal(
		tags_of("<plaintext><p>raw</p>")?, ["html", "head", "body", "plaintext"]
	)?
	expect_equal(collect_text(parse("<plaintext><p>raw</p>")?), "<p>raw</p>")?
	expect_equal(
		tags_of("<svg><title><b>ok</b></title></svg>")?,
		["html", "head", "body", "svg", "title", "b"]
	)?
}
