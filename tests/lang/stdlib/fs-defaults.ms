// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
	CopyOptions,
	copy,
	create_directory,
	list,
	read_file,
	remove,
	stat,
	temporary,
	write_file from "@std/os/fs.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",
)

fn expect_limit(outcome Void!) Void! {
	cause := expect_error(outcome)?
	expect_equal(cause.kind, "EOVERFLOW")?
	if not cause.message.starts_with("filesystem: limit exceeded") {
		return error(Error(f"wrong limit message: {cause.message}"))
	}
}

fn generic_write(path, data String) Void! {
	return write_file(path, data).wait()
}

fn generic_copy(source, destination String) Void! {
	return copy(source, destination)
}

fn generic_tree(source, destination String) Void! {
	return copy(source, destination, CopyOptions(recursive: true))
}

fn generic_directory(path String) Void! {
	return create_directory(path)
}

fn generic_remove(path String) Void! {
	return remove(path)
}

fn rejected(result Void!) Void! {
	match result {
		error(_) => return ok()
		ok(_) => return error(Error("exclusive or nonrecursive operation succeeded"))
	}
}

fn text(path String) String! {
	return ok(
		(
			(expect_ok(read_file(path).wait())?).decode_utf8()
			or panic("called get() on null")
		)
	)
}

fn argument(var log List[String], mark String, hold path String) &String {
	log.append(mark.clone())
	return path
}

fn data_argument(var log List[String]) Bytes {
	log.append("data")
	return "new".to_bytes()
}

test "filesystem writes default to exclusive creation through aliases and bounds" {
	temporary := expect_ok(temporary("manuscript-default-write-"))?
	path := f"{temporary.path()}/file"
	expect_ok(write_file(path, "first").wait())?

	write := write_file
	alias := write_file
	(rejected(alias(path, "second").wait())?)
	(rejected(write(path, "second", false).wait())?)
	(rejected(generic_write(path, "second"))?)
	expect_equal(text(path)?, "first")?
	(expect_ok(alias(path, "second", true).wait())?)
	expect_equal(text(path)?, "second")?
	(expect_ok(generic_write(f"{temporary.path()}/generic", "generic"))?)
	(rejected(write_file("", "invalid").wait())?)
}

test "filesystem file copies default to no replacement and retain byte limits" {
	temporary := expect_ok(temporary("manuscript-default-copy-"))?
	source := f"{temporary.path()}/source"
	destination := f"{temporary.path()}/destination"
	expect_ok(write_file(source, "source").wait())?

	alias := copy
	(expect_ok(alias(source, destination))?)
	expect_ok(write_file(source, "changed", true).wait())?
	(rejected(copy(source, destination))?)
	(rejected(copy(source, destination, CopyOptions(replace: false)))?)
	(rejected(generic_copy(source, destination))?)
	expect_equal(text(destination)?, "source")?
	(expect_ok(copy(source, destination, CopyOptions(replace: true)))?)
	expect_equal(text(destination)?, "changed")?
	(expect_ok(generic_copy(source, f"{temporary.path()}/generic"))?)
	(
		expect_limit(
			copy(
				source,
				f"{temporary.path()}/limited",
				CopyOptions(max_bytes: 0),
			)
		)?
	)
	(
		expect_limit(
			copy(
				source,
				f"{temporary.path()}/limited",
				CopyOptions(max_bytes: 6),
			)
		)?
	)
	(expect_ok(copy(source, f"{temporary.path()}/exact", CopyOptions(max_bytes: 7)))?)
}

test "filesystem tree copies default to no replacement with distinct budgets" {
	temporary := expect_ok(temporary("manuscript-default-tree-"))?
	source := f"{temporary.path()}/source"
	destination := f"{temporary.path()}/destination"
	tree := CopyOptions(recursive: true)
	expect_ok(create_directory(source))?
	expect_ok(write_file(f"{source}/data", "abc").wait())?

	alias := copy
	(expect_ok(alias(source, destination, tree))?)
	expect_ok(write_file(f"{source}/data", "xyz", true).wait())?
	(rejected(copy(source, destination, tree))?)
	(rejected(copy(source, destination, CopyOptions(recursive: true, replace: false)))?)
	(rejected(generic_tree(source, destination))?)
	expect_equal(text(f"{destination}/data")?, "abc")?
	(
		expect_ok(
			copy(
				source,
				destination,
				CopyOptions(recursive: true, replace: true),
			)
		)?
	)
	expect_equal(text(f"{destination}/data")?, "xyz")?
	(expect_ok(generic_tree(source, f"{temporary.path()}/generic"))?)
	(
		expect_limit(
			copy(
				source,
				f"{temporary.path()}/entries",
				CopyOptions(recursive: true, max_entries: 1),
			)
		)?
	)
	(
		expect_limit(
			copy(
				source,
				f"{temporary.path()}/bytes",
				CopyOptions(recursive: true, max_bytes: 2),
			)
		)?
	)

	invalid Void! := error(Error("filesystem: invalid input", kind: "EINVAL"))
	(
		expect_equal(
			copy(
				source,
				f"{temporary.path()}/negative-byte",
				CopyOptions(recursive: true, max_bytes: -1),
			),
			invalid,
		)?
	)
	(
		expect_ok(
			copy(
				source,
				f"{temporary.path()}/exact",
				CopyOptions(
					recursive: true,
					max_entries: 2,
					max_bytes: 3,
				),
			)
		)?
	)
}

test "filesystem tree copies reject empty and disjoint existing directories" {
	directory := temporary("manuscript-existing-tree-")?
	source := f"{directory.path()}/source"
	destination := f"{directory.path()}/destination"
	create_directory(source)?
	create_directory(destination)?

	tree := CopyOptions(recursive: true)
	empty := expect_error(copy(source, destination, tree))?
	expect_equal(empty.kind, "EEXIST")?
	write_file(f"{source}/new", "new").wait()?
	write_file(f"{destination}/keep", "keep").wait()?

	disjoint := expect_error(generic_tree(source, destination))?
	expect_equal(disjoint.kind, "EEXIST")?
	expect_equal((list(destination)?).length(), 1)?
	expect_equal(text(f"{destination}/keep")?, "keep")?
	copy(
		source,
		destination,
		CopyOptions(recursive: true, filter: fn(s, d String) Bool => false),
	)?
	expect_equal((list(destination)?).length(), 1)?
	copy(source, destination, CopyOptions(recursive: true, replace: true))?
	expect_equal(text(f"{destination}/new")?, "new")?
	expect_equal(text(f"{destination}/keep")?, "keep")?
}

test "filesystem directory creation defaults to requiring an existing parent" {
	temporary := expect_ok(temporary("manuscript-default-directory-"))?
	create := create_directory
	alias := create_directory
	child := f"{temporary.path()}/missing/child"
	(rejected(alias(child))?)
	(rejected(create(child, false))?)
	(rejected(generic_directory(child))?)
	expect_equal((expect_ok(list(temporary.path()))?).length(), 0)?
	(expect_ok(create(child, true))?)
	expect_true((expect_ok(stat(child, follow_links: false))?).is_directory())?
	(expect_ok(generic_directory(f"{temporary.path()}/generic"))?)
	(rejected(create(""))?)
}

test "filesystem removal defaults to retaining nonempty trees" {
	temporary := expect_ok(temporary("manuscript-default-remove-"))?
	directory := f"{temporary.path()}/nonempty"
	path := f"{directory}/keep"
	expect_ok(create_directory(directory))?
	expect_ok(write_file(path, "keep").wait())?

	eraser := remove
	alias := remove
	(rejected(alias(directory))?)
	(rejected(eraser(directory, false))?)
	(rejected(generic_remove(directory))?)
	expect_equal(text(path)?, "keep")?
	(expect_ok(remove(directory, recursive: true))?)

	empty := f"{temporary.path()}/empty"
	expect_ok(create_directory(empty))?
	(expect_ok(alias(empty))?)
	expect_ok(write_file(f"{temporary.path()}/file", "file").wait())?
	(expect_ok(generic_remove(f"{temporary.path()}/file"))?)
	(rejected(eraser(""))?)
}

test "filesystem default preparation retains written argument order" {
	temporary := expect_ok(temporary("manuscript-default-order-"))?
	var log List[String] = []
	(
		expect_ok(
			write_file(
				data: data_argument(log),
				path: argument(
					log,
					"path",
					f"{temporary.path()}/ordered",
				),
			).wait()
		)?
	)
	expect_equal(log, ["data", "path"])?

	copy := copy
	(
		expect_ok(
			copy(
				argument(log, "source", f"{temporary.path()}/ordered"),
				argument(log, "destination", f"{temporary.path()}/copy"),
			)
		)?
	)
	expect_equal(log, ["data", "path", "source", "destination"])?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
