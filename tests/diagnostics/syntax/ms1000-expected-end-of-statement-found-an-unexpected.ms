// conform: tags=diagnostics
// conform: phase=check
interface Read {
    fn get() Int {
        return 1
    }
}
// expect-error: MS1000 4:18-4:19 an interface operation has no body; write it in each type's method, or as a function that takes the interface, e.g. fn get(value Read) ... { ... }
