// ms: allow_effect ffi

// The stream adaptors over an open file.

import (
	Bytes from "@std/bytes.ms",
	ReadStream, WriteStream from "@std/io/io.ms",

	msstd_io_close, msstd_io_write_bytes from "@std/internal/abi/fs.ms",
	NativeFile, io_read from "@std/internal/fs/fs.ms",
	fs_file_sync from "@std/internal/fs/ops.ms",
)

// Chunks of a file from its current position, until the end.
type FileSource {
	native NativeFile
}

fn var FileSource.next() Bytes?! {
	return io_read(self.native, null)
}

fn move FileSource.close() Void! {
	return msstd_io_close(self.native)
}

// Complete writes to a file; `flush` synchronizes it.
type FileSink {
	native NativeFile
}

fn var FileSink.write(value Bytes) Void! {
	return msstd_io_write_bytes(self.native, value)
}

fn var FileSink.flush() Void! {
	return fs_file_sync(self.native)
}

fn move FileSink.close() Void! {
	return msstd_io_close(self.native)
}

// A stream of chunks read from the open file `native`; closing it closes the file.
export fn fs_file_reader(native NativeFile) ReadStream[Bytes] {
	return ReadStream[Bytes](FileSource(native))
}

// A stream that writes to the open file `native`; flushing it syncs the file.
export fn fs_file_writer(native NativeFile) WriteStream[Bytes] {
	return WriteStream[Bytes](FileSink(native))
}
