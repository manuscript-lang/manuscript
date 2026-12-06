# C ABI proposal: pressure test against real libraries

Paper test of [c-abi-externs.md](c-abi-externs.md) (with `CStr`, `Ptr[T]`, C aliases). For each API: what the binding looks like, and what breaks. Layouts checked with clang 18 where noted; runtime facts cite `src/` and `compiler/`.

Verdict legend: ✅ works as proposed · ⚠️ works with a documented rule · ❌ needs a design addition

## Popular C libraries

| Library / call | Binding sketch | Verdict |
| --- | --- | --- |
| sqlite3 `sqlite3_open(path, &db)` | `extern fn sqlite3_open(path Ptr[CChar], var db Ptr[Db]?) CInt`; `extern type Db` with `close` → `sqlite3_close` | ✅ `var` out-pointer |
| sqlite3 `sqlite3_column_text(stmt, i)` | returns `Ptr[UInt8]?`, copy with `text_at` before the next `step` | ⚠️ pointer valid only until next step; Ptr is unchecked |
| sqlite3 `sqlite3_bind_text(..., SQLITE_TRANSIENT)` | destructor arg is `(void*)-1` | ⚠️ needs `Ptr.from_address(-1)`; add it |
| zlib `deflate(&strm, flush)` | `z_stream` record with `Ptr[UInt8]` buffers from `Bytes.pointer()` | ⚠️ record holds raw pointers into Manuscript Bytes; checker can't see it, documented |
| zlib `z_stream.zalloc` field | fn-pointer field in a record | ❌ fn types inside C records not in the table |
| curl `curl_easy_setopt(h, CURLOPT_URL, url)` | variadic | ❌ varargs; and one symbol needs several signatures |
| curl write callback `(char*, size_t, size_t, void* userdata)` | top-level fn + `userdata` | ⚠️ `userdata` must carry Manuscript state: pass an index into a List, not a pointer |
| OpenSSL `SSL_CTX_new`, `SSL_free` | extern types + `close` | ✅ |
| OpenSSL `ERR_get_error` style errors | plain `CULong` | ✅ |
| libuv / GLib | callbacks on own loop threads, unions in structs | ❌ foreign-thread callbacks, unions |

## Linux-specific

| Call | Finding | Verdict |
| --- | --- | --- |
| `open(path, O_CREAT, 0644)` | variadic `mode`. Declaring it non-variadic is wrong on Apple arm64 (varargs go on the stack) | ❌ varargs required, not optional |
| `ioctl`, `fcntl`, `prctl`, `syscall` | variadic | ❌ same |
| `epoll_event` | `__attribute__((packed))` on x86-64 only: 12 bytes there (clang 18, `x86_64-linux-gnu`), 16 on arm64; `data` is a union | ❌ per-target layout and unions |
| `epoll_wait(fd, events, n, t)` | `var List[EpollEvent].pointer()` | ✅ once List buffers land |
| `io_uring` | mmap'd rings, atomic head/tail loads, `syscall` | ❌ atomics on `Ptr`, varargs `syscall` |
| `inotify` `read` | variable-length records in a byte buffer | ⚠️ parse from `Bytes` in Manuscript; fine |
| `struct stat` | differs per arch even on Linux | ❌ per-target layout |
| `sockaddr_un.sun_path[108]` | fixed array in a struct | ❌ fixed arrays |
| `errno` after any of the above | needed for nearly every call | ❌ must be in stage 1, not later |
| glibc newer than 2.28 (`close_range`, `pidfd_*` wrappers) | stub table rejects | ⚠️ link error must say "newer than glibc 2.28"; `syscall` works around |
| `pthread_create(..., fn, arg)` | fn runs on a new OS thread | ❌ crashes: compiled code masks the frame address to find its stack region (`emit_llvm.mn:452`) |

## macOS-specific

| Call | Finding | Verdict |
| --- | --- | --- |
| Metal (Objective-C) | everything goes through `objc_getClass`, `sel_registerName`, `objc_msgSend` | ❌ `objc_msgSend` is one symbol called with a different signature per selector: needs a symbol name separate from the Manuscript name |
| `objc_msgSend` returning `MTLSize` (3 × `NSUInteger`) | on x86-64 large struct returns go through `objc_msgSend_stret` | ⚠️ the binding names the right symbol; classifier handles `sret` |
| `MTLClearColor` (4 × double) | homogeneous float aggregate: 4 FP registers on arm64 | ✅ classifier must implement HFA |
| `simd_float4` fields in shader structs | 16-byte vector type, its own ABI class | ❌ no vector type; reject by-value, allow in buffers only if alignment can be stated |
| `addCompletedHandler:` (blocks) | Apple block ABI, runs on a Metal thread | ❌ blocks need extern data symbols (`_NSConcreteGlobalBlock`) and foreign-thread callbacks |
| CoreFoundation `CFStringCreateWithCString` / `CFRelease` | Create rule → owned extern type with `close` = `CFRelease`; Get rule → `&T` with `hold` | ✅ ownership modes fit refcounting well |
| `kqueue` / `struct kevent` | fixed layout, `udata` pointer | ✅ |
| `mach_absolute_time`, `mach_timebase_info(var info)` | plain | ✅ |
| Linking Metal | `sdk_stubs.mn` writes stubs only for Security, CoreFoundation, SystemConfiguration | ❌ needs `-framework NAME` and stubs for any framework |
| `dispatch_async` | block on another thread | ❌ foreign-thread callbacks |

## Windows-specific

| Call | Finding | Verdict |
| --- | --- | --- |
| `CreateFileW` | UTF-16 paths | ⚠️ add `c_wstr` (`Ptr[UInt16]`) to `@std/c.mn` |
| `GetLastError` | must be read right after the call, like errno | ❌ stage 1, same mechanism |
| `HANDLE`, `CloseHandle` | extern type + `close` | ✅ |
| `long` = 32-bit | `CLong` per target | ✅ |
| COM (`IUnknown` vtables) | call through fn pointers read from a struct | ❌ calling a C fn pointer obtained from C |
| Linking `user32.lib` etc. | `--link` takes object files only | ❌ library names (`-l`, `.lib`) |

## Semantics stress

- **Same pointer, two owners.** `fopen` result moved into a record, record cloned → extern types have no clone, so the record is not `Clonable`. ✅
- **Close order.** A `Stmt` must close before its `Db`. Fields close last-declared first; a record holding `db` then `stmt` closes `stmt` first. ✅ Separate bindings close in reverse order. ✅
- **Borrowed handle outlives owner.** `sqlite3_db_handle(hold stmt) &Db` used after `stmt` closes → checker error. ✅
- **Returned pointer into an argument.** `strchr(hold s, c) &Ptr[CChar]` keeps `s` alive. ✅ Once the Ptr is copied into a record or passed back to C, tracking ends. ⚠️ (raw by design)
- **Optional handle.** `fopen(...)` → `File?`; `null` is NULL, one word. ✅ `Ptr[T]?` the same.
- **Bool from C returning `int`.** Declaring `Bool` for an `int` result reads only the low byte. ⚠️ declare `CInt`; doc rule.
- **Enum results.** C enums are `int`; a value outside the Manuscript enum would break `match`. ⚠️ cross as `CInt` only (proposal already rejects enums).
- **Callback re-entry.** C calls back into Manuscript while a `var` borrow is live in the caller → the callback is a top-level fn and can't capture, so it can't reach the borrowed value. ✅
- **Fault inside a callback.** A Manuscript fault unwinds through C frames (`qsort`) → C state left half-done; runtime unwinding through foreign frames is unverified. ❌ needs a test; likely rule: a fault in a callback aborts the process.
- **Blocking C on the main isolate.** `sqlite3_step` on a big query stalls every task. ⚠️ run inside `promise(...)`; but a promise may start on another thread (`promise_wait.c:485`), so thread-affine libraries (sqlite single-thread mode, OpenGL contexts, Cocoa UI on main thread) need "stay on this thread". ❌ no way to pin today.
- **Stack.** 512 KB task stacks (`layout.h:22`). Metal/Cocoa calls are deep. ⚠️ likely fine; a deep C call reports stack overflow.

## How revision 4 answers each ❌

| Gap | Answer |
| --- | --- |
| Varargs (`open`, `fcntl`, `ioctl`, `curl_easy_setopt`, `syscall`) | `... name Type` with fixed types per declaration; classifier places them per target |
| One symbol, many signatures (`objc_msgSend`) | one `extern fn` per module, renamed with `import ... as` |
| errno / `GetLastError` | saved right after the call in functions that read it; stage 1 |
| C function pointers (vtables, `zalloc`, `dlsym`) | `CFn[F]`, one word, callable, allowed in records |
| Fixed arrays (`sun_path[108]`) | `Array[T, N]` (language addition, flattened in shapes) |
| Per-target layouts (`epoll_event`, `struct stat`) | `os()`/`arch()` folded at compile time; one record per target, picked by a branch; packed fields split |
| Unions (`epoll_data`, `sockaddr`) | the member the program uses; one extern per variant passed; no casts |
| Linking libraries and frameworks | `[link]` in `mn.toml`; macOS `-U` dynamic lookup plus install names; Windows import libraries written by the linker step |
| Foreign-thread callbacks (pthreads, dispatch, Metal, audio) | `CFn` only from thread-free functions (inferred): no runtime, so any thread is safe |
| Faults or cancellation through C frames | cannot happen: thread-free callbacks never fault into the runtime (overflow aborts) |
| io_uring atomics | `Ptr` atomics |
| Apple blocks | records + `CFn` + `extern _NSConcreteGlobalBlock`; no sugar |
| Cranelift cannot express `sret`, stack structs, `al` (frozen shim) | LLVM adapter per such signature, from the same classifier |

Still out of scope: AppKit UI on the process main thread (needs runtime change), COM methods returning structs, SIMD by value, `long double`, bitfields.

## Revision 5: explicitness audit

Every rule was checked for something the compiler decides that the code does not say.

| Was implicit | Problem | Now explicit |
| --- | --- | --- |
| `Db?` ↔ NULL, `var db` temporaries | hidden conversion and copy-back | gone: every pointer is `Ptr[...]`, out-params are `Ptr[Ptr[T]]` with `pointer_to(raw)` |
| `move`/`hold` on externs | ownership hidden in the call | gone: ownership lives in a normal type with `close` |
| `CLong` etc. as aliases | `CLong + Int` compiles on Linux, fails on Windows | distinct number types with explicit conversions |
| any record whose fields fit is a C struct | a Manuscript record silently gets a frozen ABI | only `extern type T { fields }` is a C struct |
| `c_errno()` reads "the last call in this function" | depends on position; easy to read the wrong call | `CErrno[T]` result type on the extern: value and errno come back together |
| `Ptr.cast`, `void*`, int-to-pointer | any pointer could become any other | gone: generic externs with `T` only under `Ptr` (`qsort[T]`), `CIntPtr` for integer slots |
| plain function coerced to `CFn` | hidden thunk | `c_fn(compare)`; called with `.call(...)` |
| varargs default promotions | `Float32` silently becomes `double` | only promoted types allowed after `...` |
| `os()` dropping branches | looked like an optimization that decides linking | stated language rule: `os()`/`arch()` are target constants; other branches are type-checked, not compiled |
| macOS `-U` dynamic lookup, generated stubs | symbol bound to whatever library has it at run time | real SDK and import libraries; the linker binds and reports duplicates |
| `.pointer()` borrow | unclear if copies escape | ordinary borrow; storing it is rejected today (verified with `mn check`); escaping needs `.clone()` |

Still decided by the compiler, on purpose, because the C ABI fixes them and the code cannot get them wrong: register and stack placement of arguments, narrow-int extension, hidden struct-return pointers, the LLVM adapter Cranelift uses for those, and how a `c_fn` callback is entered (no runtime; a fault aborts).
