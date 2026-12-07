import (
	walk from "@std/os/tree.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",

	files from "@assets",
)

test "embedded files read back byte for byte" {
	tree := files()
	(
		expect_equal(
			expect_ok(tree.read("hello.txt", null))?,
			"hello {braces} and \"quotes\"\n".to_bytes(),
		)?
	)
	(expect_equal(expect_ok(tree.read("nested/deep.txt", null))?, "deep\n".to_bytes())?)

	data := expect_ok(tree.read("data.bin", null))?
	expect_equal(data.length(), 256)?
	expect_equal(data.get_or(255, 0).to_int(), 255)?
}

test "embedded tree walks in name order" {
	found := expect_ok(walk(files()))?
	(
		expect_equal(
			found.map(e => e.path.clone()),
			["data.bin", "hello.txt", "nested", "nested/deep.txt"],
		)?
	)
}

test "missing embedded files report NotFound" {
	(
		expect_equal(
			expect_error(files().read("nope.txt", null))?,
			Error("filesystem: file or directory not found", kind: "ENOENT"),
		)?
	)
}

test "embedded trees respect read limits and directories" {
	tree := files()
	(
		expect_equal(
			expect_error(tree.read("data.bin", 10))?,
			Error("filesystem: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_equal(
			expect_error(tree.read("nested", null))?,
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_equal(
			expect_error(tree.children("hello.txt", null))?,
			Error("filesystem: invalid input", kind: "EINVAL"),
		)?
	)
}
