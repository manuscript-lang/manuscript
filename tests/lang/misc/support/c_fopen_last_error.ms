// ms: allow_effect ffi

// `fopen` declared a second time, with its error read through CLastError. The test imports
// it under another name.
import CChar, CLastError, ConstPtr, Ptr from "@std/c.ms"

export extern fn fopen(path, mode ConstPtr[CChar]) CLastError[Ptr[Void]?]
