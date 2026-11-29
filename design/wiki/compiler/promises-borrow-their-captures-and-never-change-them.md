[Wiki](../index.md) › [Compiler and build](index.md)

# Promises borrow their captures and never change them

Verified: a call to a source function returning `Promise` with a closure starts concurrent work (`src/compiler/own/`); captures are read-only and borrowed until the promise holder's scope ends (or moved into `wait_all`, lists, or assignments), because `wait()` does not consume the promise and work only ends on drop.

- Escaping/returned/assigned promises (`return promise(...)`, `o = promise(...)`, or a promise returned inside a lambda) move their captures (`returned_promises_own_captures`), matching closure escape rules.
- `var` parameters or `var` receivers cannot be captured by an escaping closure or returned promise (#4146). A promise stored inside a container (`acc.tasks.append(promise(...))`) borrows at the container's root, so it cannot read loop-body locals (#4148).

Apply when: changing closure/promise capture ownership, `Promise` parameters, or scope-end cleanup.
Evidence: `src/compiler/own/`, `tests/checks/ownership-counts/`, `tests/lang/` (`promise*` fixtures).
Verify: returning a promise capturing a local without moving or cloning fails `ms check`; `make leak-check` passes.
