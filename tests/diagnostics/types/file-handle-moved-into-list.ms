// conform: tags=testing,tier-io
// conform: phase=check
import OpenMode, open from "@std/os/fs.ms"

// A file handle has one owner: moving it into a list ends its use here.
fn reuse(path &String) UInt! {
	file := open(path, OpenMode.Read)?
	owners := [file]
	info := file.stat()?
	return ok(info.size + owners.length())
}
// expect-error: MS3000 8:5 resource `file` is moved here but used again later; move it only at its last use
