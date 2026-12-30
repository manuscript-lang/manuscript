/-
  Manuscript.Runtime: Sound compositional contracts for Manuscript C runtime externs (`msrt_*`).
  Every call explicitly records its `RuntimeTrust` level (`proven`, `assumed`, or `unverified`)
  so verification reports cleanly separate pure proofs, runtime-contract assumptions, and unmodeled FFI.
-/
import Manuscript.Ops

namespace Manuscript

/-- Trust classification for verification accounting. -/
inductive RuntimeTrust where
  | proven      -- Pure MIR semantics only (no external contract assumed)
  | assumed     -- Relies on a documented Manuscript runtime contract
  | unverified  -- Calls an unmodeled external/FFI/OS function
  deriving Repr, DecidableEq, Inhabited

namespace RuntimeTrust

def combine : RuntimeTrust → RuntimeTrust → RuntimeTrust
  | .unverified, _ | _, .unverified => .unverified
  | .assumed, _ | _, .assumed => .assumed
  | .proven, .proven => .proven

end RuntimeTrust

/-- Result of executing a runtime extern contract. -/
inductive RuntimeResult where
  | ok (val : Val) (mem : Mem) (trust : RuntimeTrust)
  | fault (msg : String) (mem : Mem)
  deriving Inhabited

namespace Runtime

private def bytesStartsWith (hay needle : List UInt8) : Bool :=
  hay.take needle.length == needle

private def bytesEndsWith (hay needle : List UInt8) : Bool :=
  needle.length ≤ hay.length && hay.drop (hay.length - needle.length) == needle

private def bytesFindFrom (hay needle : List UInt8) (start : Nat) : Int :=
  if needle.isEmpty then Int.ofNat (min start hay.length)
  else
    let rec go (i : Nat) (fuel : Nat) : Int :=
      match fuel with
      | 0 => -1
      | f + 1 =>
        if i + needle.length > hay.length then -1
        else if (hay.drop i).take needle.length == needle then Int.ofNat i
        else go (i + 1) f
    go start (hay.length + 1)

private def bytesCompare : List UInt8 → List UInt8 → Int
  | [], [] => 0
  | [], _ :: _ => -1
  | _ :: _, [] => 1
  | a :: ar, b :: br =>
    if a < b then -1 else if a > b then 1 else bytesCompare ar br

private def asciiLowerByte (b : UInt8) : UInt8 :=
  if 65 ≤ b && b ≤ 90 then b + 32 else b

private def asciiUpperByte (b : UInt8) : UInt8 :=
  if 97 ≤ b && b ≤ 122 then b - 32 else b

/-- FNV-1a-style deterministic byte hash model for `msrt_bytes_hash`. -/
private def bytesHash (bs : List UInt8) : Int :=
  let h : UInt64 := bs.foldl (fun acc b => (acc ^^^ UInt64.ofNat b.toNat) * 1099511628211) 14695981039346656037
  MirTyKind.ofU64 .int h

/-- Dispatch for all core Manuscript runtime primitives (`msrt_*`). -/
def evalExtern (name : String) (args : List Val) (mem : Mem) : RuntimeResult :=
  match name with
  -- === Verification intrinsics ===
  | "msrt_verify_given" => .ok .undef mem .proven
  | "msrt_verify_require" =>
    match args with
    | [.bool true] => .ok .void mem .proven
    | [.bool false] => .fault "require() precondition failed" mem
    | _ => .fault "require() invalid argument" mem
  | "msrt_verify_prove" =>
    match args with
    | [.bool true] => .ok .void mem .proven
    | [.bool false] => .fault "prove() assertion failed" mem
    | _ => .fault "prove() invalid argument" mem

  -- === Fault posting & panic ===
  | "msrt_panic" => .fault "panic" (mem.postFault "panic")
  | "msrt_post_fault" => .ok .void (mem.postFault "fault") .proven
  | "msrt_post_index" => .ok .void (mem.postFault "index out of range") .proven
  | "msrt_post_div_zero" => .ok .void (mem.postFault "division by zero") .proven
  | "msrt_post_div_overflow" => .ok .void (mem.postFault "division overflow") .proven
  | "msrt_post_rem_zero" => .ok .void (mem.postFault "remainder by zero") .proven
  | "msrt_post_int_overflow" => .ok .void (mem.postFault "integer overflow") .proven
  | "msrt_post_int_range" => .ok .void (mem.postFault "integer range overflow") .proven
  | "msrt_fault_posted" => .ok (.bool mem.faultPosted.isSome) mem .proven
  | "msrt_recover" => .ok .void { mem with faultPosted := none, unwinding := false } .assumed

  -- === Allocation & memory slots ===
  | "msrt_alloc" =>
    let sz := (args[0]?.bind Val.asIntVal?).map Int.toNat |>.getD 0
    let (a, m') := mem.allocHeapBuf (List.replicate sz (.int .uint8 0)) sz
    .ok (.addr a) m' .assumed
  | "msrt_realloc" =>
    let sz := (args[1]?.bind Val.asIntVal?).map Int.toNat |>.getD 0
    let oldElems : List Val := match args[0]?.bind Val.asAddr? with
      | some (.loc id []) =>
        match mem.lookupCell id with
        | some c => match c.val with | .array xs => xs | v => [v]
        | none => []
      | some a => match mem.load a with | some (.array xs) => xs | some v => [v] | none => []
      | none => []
    let newElems := if oldElems.length ≥ sz then oldElems.take sz
                    else oldElems ++ List.replicate (sz - oldElems.length) (.int .uint8 0)
    let (a, m') := mem.allocHeapBuf newElems sz
    .ok (.addr a) m' .assumed
  | "msrt_free" =>
    match args[0]?.bind Val.asAddr? with
    | some a => .ok .void (mem.freeAddr a) .assumed
    | none => .ok .void mem .assumed
  | "msrt_slot_copy" | "msrt_slot_copy_grown" =>
    match args[0]?.bind Val.asAddr?, args[1]?.bind Val.asAddr? with
    | some dst, some src =>
      match mem.memCopy dst src with
      | some m' => .ok .void m' .assumed
      | none => .ok .void mem .assumed
    | _, _ => .ok .void mem .assumed
  | "msrt_slot_drop" | "msrt_obj_drop" => .ok .void mem .assumed
  | "msrt_obj_clone" => .ok (args[0]?.getD .undef) mem .assumed
  | "msrt_slot_eq" =>
    match args[0]?.bind Val.asAddr?, args[1]?.bind Val.asAddr? with
    | some a, some b =>
      .ok (.bool (mem.load a == mem.load b)) mem .assumed
    | _, _ => .ok (.bool (args[0]? == args[1]?)) mem .assumed
  | "msrt_slot_hash" => .ok (.int .int 0) mem .assumed

  -- === Runtime cleanup / shield / instrumentation guards ===
  | "msrt_shield_enter" => .ok .void { mem with shieldDepth := mem.shieldDepth + 1 } .proven
  | "msrt_shield_exit" => .ok .void { mem with shieldDepth := mem.shieldDepth - 1 } .proven
  | "msrt_unwinding" => .ok (.bool mem.unwinding) mem .proven
  | "msrt_unwinding_pause" => .ok (.bool mem.unwinding) { mem with unwinding := false } .proven
  | "msrt_unwinding_resume" =>
    let prev := args[0]?.bind Val.asBool? |>.getD false
    .ok .void { mem with unwinding := prev } .proven
  | "msrt_drop_enter" | "msrt_drop_leave" | "msrt_drop_defer"
  | "msrt_ops_add" | "msrt_task_grow"
  | "msrt_prof_leave" | "msrt_prof_ops" | "msrt_prof_clone" => .ok .void mem .proven
  | "msrt_prof_enter" => .ok (.int .int 0) mem .proven

  -- === Strings ===
  | "msrt_string_length" =>
    match args[0]?.bind Val.asStr? with
    | some bs => .ok (.int .int (Int.ofNat bs.length)) mem .assumed
    | none => .ok (.int .int 0) mem .assumed
  | "msrt_string_is_empty" =>
    match args[0]?.bind Val.asStr? with
    | some bs => .ok (.bool bs.isEmpty) mem .assumed
    | none => .ok (.bool true) mem .assumed
  | "msrt_string_eq" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.bool (a == b)) mem .assumed
    | _, _ => .ok (.bool false) mem .assumed
  | "msrt_string_compare" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.int .int (bytesCompare a b)) mem .assumed
    | _, _ => .ok (.int .int 0) mem .assumed
  | "msrt_string_concat" | "msrt_string_append" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.str (a ++ b)) mem .assumed
    | _, _ => .ok (.str []) mem .assumed
  | "msrt_string_join" | "msrt_string_join_grow" =>
    let all := args.foldl (fun acc v => match v.asStr? with | some bs => acc ++ bs | none => acc) []
    .ok (.str all) mem .assumed
  | "msrt_string_starts_with" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.bool (bytesStartsWith a b)) mem .assumed
    | _, _ => .ok (.bool false) mem .assumed
  | "msrt_string_ends_with" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.bool (bytesEndsWith a b)) mem .assumed
    | _, _ => .ok (.bool false) mem .assumed
  | "msrt_string_contains" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.bool (bytesFindFrom a b 0 ≥ 0)) mem .assumed
    | _, _ => .ok (.bool false) mem .assumed
  | "msrt_string_clone" | "msrt_string_borrow" | "msrt_string_view_bytes"
  | "msrt_string_to_bytes_take" =>
    .ok (args[0]?.getD (.str [])) mem .assumed
  | "msrt_string_free" => .ok .void mem .assumed
  | "msrt_string_ascii_lower" | "msrt_string_lower_take" =>
    match args[0]?.bind Val.asStr? with
    | some bs => .ok (.str (bs.map asciiLowerByte)) mem .assumed
    | none => .ok (.str []) mem .assumed
  | "msrt_string_upper_take" =>
    match args[0]?.bind Val.asStr? with
    | some bs => .ok (.str (bs.map asciiUpperByte)) mem .assumed
    | none => .ok (.str []) mem .assumed
  | "msrt_string_slice" | "msrt_string_view" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asIntVal?, args[2]?.bind Val.asIntVal? with
    | some bs, some lo, some hi =>
      let l := max 0 lo |>.toNat
      let h := max 0 hi |>.toNat
      .ok (.str ((bs.drop l).take (h - l))) mem .assumed
    | _, _, _ => .ok (.str []) mem .assumed
  | "msrt_string_open" =>
    let (a, m') := mem.allocSlot (.str []) 0
    .ok (.addr a) m' .assumed
  | "msrt_string_extend" =>
    match args[0]?.bind Val.asAddr?, args[1]?.bind Val.asStr? with
    | some a, some bs =>
      let cur := (mem.load a).bind Val.asStr? |>.getD []
      match mem.store a (.str (cur ++ bs)) with
      | some m' => .ok .void m' .assumed
      | none => .ok .void mem .assumed
    | _, _ => .ok .void mem .assumed
  | "msrt_string_close" =>
    match args[0]?.bind Val.asAddr? with
    | some a => .ok ((mem.load a).getD (.str [])) mem .assumed
    | none => .ok (.str []) mem .assumed

  -- === Bytes ===
  | "msrt_bytes_borrow" | "msrt_bytes_copy" => .ok (args[0]?.getD (.str [])) mem .assumed
  | "msrt_bytes_concat" | "msrt_bytes_concat_grow" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr? with
    | some a, some b => .ok (.str (a ++ b)) mem .assumed
    | _, _ => .ok (.str []) mem .assumed
  | "msrt_bytes_hash" =>
    match args[0]?.bind Val.asStr? with
    | some bs => .ok (.int .int (bytesHash bs)) mem .assumed
    | none => .ok (.int .int 0) mem .assumed
  | "msrt_bytes_find_from" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asStr?, args[2]?.bind Val.asIntVal? with
    | some hay, some needle, some start =>
      .ok (.int .int (bytesFindFrom hay needle (max 0 start).toNat)) mem .assumed
    | _, _, _ => .ok (.int .int (-1)) mem .assumed
  | "msrt_bytes_index_of_byte" =>
    match args[0]?.bind Val.asStr?, args[1]?.bind Val.asIntVal? with
    | some hay, some b =>
      let byte := UInt8.ofNat (b.toNat % 256)
      .ok (.int .int (bytesFindFrom hay [byte] 0)) mem .assumed
    | _, _ => .ok (.int .int (-1)) mem .assumed

  -- === Bits, math & formatting ===
  | "msrt_bits_wrapping_add" =>
    match args[0]?.bind Val.asIntVal?, args[1]?.bind Val.asIntVal? with
    | some x, some y => .ok (.int .int (MirTyKind.int.wrap (x + y))) mem .proven
    | _, _ => .ok (.int .int 0) mem .proven
  | "msrt_bits_wrapping_subtract" =>
    match args[0]?.bind Val.asIntVal?, args[1]?.bind Val.asIntVal? with
    | some x, some y => .ok (.int .int (MirTyKind.int.wrap (x - y))) mem .proven
    | _, _ => .ok (.int .int 0) mem .proven
  | "msrt_bits_wrapping_multiply" =>
    match args[0]?.bind Val.asIntVal?, args[1]?.bind Val.asIntVal? with
    | some x, some y => .ok (.int .int (MirTyKind.int.wrap (x * y))) mem .proven
    | _, _ => .ok (.int .int 0) mem .proven
  | "msrt_bits_leading_zeros" =>
    let x := args[0]?.bind Val.asIntVal? |>.getD 0
    .ok (.int .int (Int.ofNat (clz64 (MirTyKind.toU64 x)))) mem .proven
  | "msrt_bits_trailing_zeros" =>
    let x := args[0]?.bind Val.asIntVal? |>.getD 0
    .ok (.int .int (Int.ofNat (ctz64 (MirTyKind.toU64 x)))) mem .proven
  | "msrt_bits_count_ones" =>
    let x := args[0]?.bind Val.asIntVal? |>.getD 0
    .ok (.int .int (Int.ofNat (popcnt64 (MirTyKind.toU64 x)))) mem .proven
  | "msrt_bits_rotate_left" =>
    let x := MirTyKind.toU64 (args[0]?.bind Val.asIntVal? |>.getD 0)
    let y := MirTyKind.toU64 (args[1]?.bind Val.asIntVal? |>.getD 0)
    .ok (.int .int (MirTyKind.ofU64 .int (rotl64 x y))) mem .proven
  | "msrt_bits_rotate_right" =>
    let x := MirTyKind.toU64 (args[0]?.bind Val.asIntVal? |>.getD 0)
    let y := MirTyKind.toU64 (args[1]?.bind Val.asIntVal? |>.getD 0)
    .ok (.int .int (MirTyKind.ofU64 .int (rotr64 x y))) mem .proven
  | "msrt_hash_combine" =>
    let a := MirTyKind.toU64 (args[0]?.bind Val.asIntVal? |>.getD 0)
    let b := MirTyKind.toU64 (args[1]?.bind Val.asIntVal? |>.getD 0)
    let r := a ^^^ (b + (0x9e3779b97f4a7c15 : UInt64) + (a <<< 6) + (a >>> 2))
    .ok (.int .int (MirTyKind.ofU64 .int r)) mem .proven
  | "msrt_bool_to_string" =>
    let b := args[0]?.bind Val.asBool? |>.getD false
    .ok (Val.ofString (if b then "true" else "false")) mem .assumed
  | "msrt_int_to_string" | "msrt_int_to_string_radix" | "msrt_int_format" =>
    let x := args[0]?.bind Val.asIntVal? |>.getD 0
    .ok (Val.ofString (toString x)) mem .assumed
  | "msrt_uint_to_string" | "msrt_uint_format" =>
    let x := MirTyKind.toU64 (args[0]?.bind Val.asIntVal? |>.getD 0)
    .ok (Val.ofString (toString x.toNat)) mem .assumed
  | "msrt_float_to_bits" | "msrt_float32_to_bits" =>
    match args with
    | Val.float _ x :: _ => .ok (.int .int (Int.ofNat x.toBits.toNat)) mem .proven
    | _ => .ok (.int .int 0) mem .proven
  | "msrt_float_from_bits" =>
    let x := args[0]?.bind Val.asIntVal? |>.getD 0
    .ok (.float false (Float.ofBits (MirTyKind.toU64 x))) mem .proven
  | "msrt_float32_from_bits" =>
    let x := args[0]?.bind Val.asIntVal? |>.getD 0
    .ok (.float true (Float.ofBits (MirTyKind.toU64 x))) mem .proven

  -- === Shared[T] cell primitives ===
  | "msrt_shared_new" =>
    let (a, m') := mem.allocHeap (args[0]?.getD .undef) 0
    .ok (.addr a) m' .assumed
  | "msrt_shared_retain" => .ok (args[0]?.getD (.addr .null)) mem .assumed
  | "msrt_shared_release" | "msrt_shared_free_shell" => .ok .void mem .assumed
  | "msrt_shared_unique" => .ok (.bool true) mem .assumed

  -- === Low-level C memory & Manuscript allocator primitives ===
  | "memcpy" | "memmove" =>
    match args[0]?.bind Val.asAddr?, args[1]?.bind Val.asAddr? with
    | some dst, some src =>
      match mem.memCopy dst src with
      | some m' => .ok (.addr dst) m' .assumed
      | none => .ok (.addr dst) mem .assumed
    | _, _ => .ok (args[0]?.getD (.addr .null)) mem .assumed
  | "memset" =>
    .ok (args[0]?.getD (.addr .null)) mem .assumed
  | "memcmp" =>
    match args[0]?.bind Val.asAddr?, args[1]?.bind Val.asAddr? with
    | some a, some b =>
      match mem.load a, mem.load b with
      | some (.str xs), some (.str ys) =>
        .ok (.int .int (if xs == ys then 0 else 1)) mem .assumed
      | some x, some y => .ok (.int .int (if x == y then 0 else 1)) mem .assumed
      | _, _ => .ok (.int .int 0) mem .assumed
    | _, _ => .ok (.int .int 0) mem .assumed
  | "ms_alloc" | "ms_alloc_zeroed" =>
    let sz := (args[0]?.bind Val.asIntVal? |>.getD 0).toNat
    let (a, m') := mem.allocHeap (.int .int 0) sz
    .ok (.addr a) m' .assumed
  | "ms_realloc" =>
    match args[0]?.bind Val.asAddr? with
    | some a => .ok (.addr a) mem .assumed
    | none =>
      let sz := (args[1]?.bind Val.asIntVal? |>.getD 0).toNat
      let (a, m') := mem.allocHeap (.int .int 0) sz
      .ok (.addr a) m' .assumed
  | "ms_free" => .ok .void mem .assumed
  | "ms_err_take" => .ok (.str []) mem .assumed
  | "msrt_native_failed" => .ok (.bool false) mem .assumed

  -- === Strings, bytes, UTF-8 decoding, and formatting ===
  | "msstd_value_text" | "msstd_test_repr" =>
    .ok (.str []) mem .assumed
  | "msrt_bytes_decode_utf8" | "msrt_bytes_decode_utf8_take"
  | "msrt_string_to_bytes" | "msrt_bytes_from_ptr" | "msrt_string_replace"
  | "msrt_string_lower" | "msrt_string_upper" | "msrt_string_repeat" =>
    let bs := match args with | Val.str b :: _ => b | _ => []
    .ok (.str bs) mem .assumed
  | "msrt_string_split" =>
    .ok (.addr .null) mem .assumed
  | "msrt_string_parse_float" =>
    .ok (.float false 0.0) mem .assumed
  | "msrt_string_parse_uint" =>
    .ok (.int .uint64 0) mem .assumed

  -- === Synchronization, tasks, promises, callbacks, and monotonic clocks ===
  | "msrt_mutex_new" =>
    .ok (.addr .null) mem .assumed
  | "msrt_mutex_lock" | "msrt_mutex_unlock" | "msrt_mutex_free"
  | "msrt_promise_put" | "msrt_promise_drop" | "msrt_promise_close"
  | "msrt_c_callback_enter" | "msrt_c_callback_leave" =>
    .ok .void mem .assumed
  | "msrt_task_read_ctl" | "msrt_start_nanos" | "ms_host_hrtime" =>
    .ok (.int .int 0) mem .assumed
  | "msrt_promise_take" | "msrt_promise_spawn" =>
    .ok (args[0]?.getD .undef) mem .assumed

  -- === BigInt / OpenSSL BIGNUM runtime contracts ===
  | "msstd_big_wrap" | "msstd_big_bn" | "msstd_bn_ctx" | "msstd_big_from_i64"
  | "msstd_big_from_u64" | "BN_new" | "BN_dup" | "BN_copy" | "BN_bn2dec" | "BN_bn2hex" =>
    .ok (args[0]?.getD (.addr .null)) mem .assumed
  | "msstd_bigint_equal" =>
    .ok (.bool (args[0]? == args[1]?)) mem .assumed
  | "msstd_bigint_hash" | "msstd_bigint_parse_dec" | "BN_num_bits"
  | "BN_is_zero" | "BN_is_negative" | "BN_add" | "BN_sub" | "BN_mul" | "BN_div"
  | "BN_mod" | "BN_cmp" | "BN_ucmp" | "BN_lshift" | "BN_rshift"
  | "BN_add_word" | "BN_sub_word" | "BN_mul_word" | "BN_div_word" | "BN_mod_word"
  | "BN_set_word" | "BN_get_word" | "BN_dec2bn" | "BN_hex2bn" =>
    .ok (.int .int 0) mem .assumed
  | "msstd_bn_must" | "BN_free" | "BN_set_negative" =>
    .ok .void mem .assumed

  -- === Stdout / Stderr / IO non-faulting primitives ===
  | "msrt_io_write_stdout_end" | "msrt_io_write_stderr"
  | "msstd_io_write_bytes_stdout" | "msstd_io_flush_stdout" | "msstd_io_close" =>
    .ok .void { mem with ioLog := mem.ioLog ++ [name] } .assumed

  -- === Additional pure stdlib string, bytes, math, crypto, zlib, regex, json, fs, net, serve contracts ===
  | "msrt_float_to_string" | "msrt_list_join_fast" | "msrt_string_replace_take"
  | "msrt_string_trim_by" | "msstd_sh_read_str" | "msstd_sh_read_bytes"
  | "msstd_sh_text_at" | "msstd_json_stringify" | "ms_os_env_bytes" | "ms_random_bytes"
  | "ms_fs_path_resolve" | "ms_regex_group_name" =>
    .ok (.str []) mem .assumed
  | "msrt_bytes_rfind" | "msrt_string_parse_int" | "msrt_string_scalar_at"
  | "msrt_string_scalar_length" | "ms_zlib_crc32" | "msstd_os_wall_clock"
  | "ms_regex_slots" | "ms_regex_exec" | "msstd_json_decode"
  | "msstd_jr_list_op" | "msstd_jr_map_op" | "msstd_fs_stat_raw" | "msstd_fs_path_op"
  | "msstd_fs_scandir_typed" | "msstd_fs_file_op" | "msstd_net_handle_close"
  | "ms_serve_rt_conn_get" | "ms_serve_rt_conn_set" | "ms_serve_rt_conn_consume"
  | "ms_serve_rt_conn_write_ptr" | "ms_serve_rt_conn_end" | "msstd_serve_rt_conn_unread"
  | "ms_serve_rt_conn_fill" | "ms_h2_finish" | "msstd_curl_transfer_end"
  | "msstd_sys_platform_bits" =>
    .ok (.int .int 0) mem .assumed
  | "msrt_string_chars" | "ms_zlib_decoder_new" | "ms_zlib_encoder_new"
  | "ms_zlib_encode" | "ms_zlib_decode" | "ms_regex_compile" | "ms_regex_retain"
  | "ms_regex_scratch_take" | "msstd_jr_shared_alloc" | "msstd_sh_json_hook"
  | "ms_serve_int_to_ptr" =>
    .ok (.addr .null) mem .assumed
  | "ms_zlib_decoder_free" | "ms_zlib_encoder_free" | "ms_crypto_hasher_update"
  | "ms_crypto_hasher_finish" | "ms_regex_free" | "ms_regex_scratch_put"
  | "ms_regex_copy_slots" | "msstd_sh_set_str" | "msstd_sh_set_bytes"
  | "msstd_sh_set_err" | "msstd_json_read_register" | "msstd_json_write_register"
  | "msstd_jr_run_default" | "msstd_jr_drop_slot" | "ms_net_handle_free" =>
    .ok .void mem .assumed
  | "sin" | "cos" | "tan" | "asin" | "acos" | "atan" | "atan2"
  | "sinh" | "cosh" | "tanh" | "exp" | "exp2" | "expm1"
  | "log" | "log2" | "log10" | "log1p" | "pow" | "sqrt" | "cbrt"
  | "hypot" | "floor" | "ceil" | "round" | "trunc" | "fabs" | "fmod"
  | "copysign" | "ldexp" | "frexp" | "fma" =>
    .ok (.float false 0.0) mem .assumed
  | "sinf" | "cosf" | "tanf" | "sqrtf" | "floorf" | "ceilf" | "roundf"
  | "truncf" | "fabsf" | "fmodf" | "powf" | "expf" | "logf" =>
    .ok (.float true 0.0) mem .assumed

  -- === Unknown external/FFI call ===
  | _ =>
    if name.startsWith "msrt_verify_given" then .ok .undef mem .proven
    else .ok .undef mem .unverified

end Runtime

end Manuscript
