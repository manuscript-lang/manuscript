[Wiki](../index.md) › [Standard-library design](index.md)

# Text in, bytes by explicit sibling

Decision: write-like operations that are not streams accept `String`; the raw form is a `_bytes` sibling (such as `send_bytes`). Files and HTTP requests are exceptions: `write_file`, `append_file`, `write_atomic`, `FileHandle.write`, `write_at`, `net.request`, and `HttpClient.request` take the `Writable` interface (`String` and `Bytes` implement it), so they need no `_bytes` pair. Stream writes use generic `WriteStream[T]` (`WriteStream[Bytes]` via `stdout_bytes()`). Details are in [Runtime](../runtime/index.md).


Apply when: adding a socket, file, or HTTP write that is not a `WriteStream`.
Evidence: commits f42b47f1 and cd1ab831.
Verify: `stdout().write("text")` and `stdout_bytes().write(bytes)` both check (`mn check`).
