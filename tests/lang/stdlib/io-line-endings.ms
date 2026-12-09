// conform: tags=testing,tier-io
// conform: phase=test
import (
	lines from "@std/io/steps.ms",
	collect, from_bytes, from_list from "@std/io/streams.ms",
	OpenMode, OpenOptions, open, temporary, write_file from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",

	memory from "./support/streams.ms",
)

test "an unterminated carriage return remains line content" {
	temporary := temporary("manuscript-line-endings-")?
	path := f"{temporary.path()}/line.txt"

	for text in ["\r", "tail\r", "tail\r\r"] {
		write_file(path, text, replace: true).wait()?

		file := open(path, OpenMode.Read, OpenOptions(permissions: 384))?
		found := collect(lines(file.reader()?), null)?
		expect_equal(found, [text])?
	}
}

test "file and memory line readers agree on endings and byte limits" {
	limits List[UInt?] := [null, 0, 1, 2, 3, 8]
	temporary := temporary("manuscript-line-parity-")?
	path := f"{temporary.path()}/lines.txt"

	for text in ["", "a", "a\n", "a\r\n", "a\r", "\r", "\r\n", "a\nb\r", "é\r", "🙂\r\n"] {
		for limit in limits {
			write_file(path, text, replace: true).wait()?

			file := open(path, OpenMode.Read, OpenOptions(permissions: 384))?
			actual := collect(lines(file.reader()?, limit), null)
			expect_equal(actual, collect(lines(memory(text), limit), null))?
		}
	}
}

test "a carriage return split from its newline does not count toward the limit" {
	chunks := ["abc\r".to_bytes(), "\n".to_bytes()]
	found := collect(lines(from_list(chunks), 3), null)?
	expect_equal(found, ["abc"])?
}

test "an unterminated carriage return counts toward the limit at the end" {
	found := collect(lines(from_list(["abc\r".to_bytes()]), 3), null)
	expect_equal(found.is_error(), true)?
}

test "a line that is not valid UTF-8 is an error, not an empty line" {
	bad := "ok\n".to_bytes().concat("\u{ff}".to_bytes().slice(0, 1).get()).concat(
		"\nnext\n".to_bytes()
	)
	found := collect(lines(from_bytes(bad)), null)
	expect_equal(found.err().kind, "EBADMSG")?
}

test "lines decode in place across chunks with non-ASCII text and a final unterminated line" {
	var source = ""
	var expected List[String] = []

	for i in 0..3000 {
		text := f"ligne {i} é日本"
		expected.append(text.clone())
		source += text
		source += if i % 2 == 0 { "\r\n" } else { "\n" }
	}

	expected.append("last")
	source += "last"

	found := collect(lines(memory(source, 7)), null)?
	expect_equal(found, expected)?
}

test "long lines cross small chunks without changing output" {
	text := "é日本".repeat(8192)
	chunk_list List[UInt] := [1, 7, 64, 4096]

	for chunk in chunk_list {
		source := f"{text}\r\nnext\n{text}"
		found := collect(lines(from_bytes(source.to_bytes(), chunk)), null)?
		expect_equal(found, [text.clone(), "next", text.clone()])?
	}
}

test "empty chunks preserve pending carriage returns and byte budgets" {
	for tail in ["\n", ""] {
		chunks := ["abc\r".to_bytes(), "".to_bytes(), "".to_bytes(), tail.to_bytes()]
		found := collect(lines(from_list(chunks), 3), null)

		if tail == "\n" {
			expect_equal(found, ok(["abc"]))?
		} else {
			expect_equal(found.err().kind, "EOVERFLOW")?
		}
	}
}
// expect-exit: 0
// expect-tests: passed=8 failed=0
