// A sort for a known comparator: the runtime's stable merge sort (src/base/sort.c, same
// steps and same order of comparisons) written out for one element type and one
// comparator, so the comparator is called directly. The runtime sort calls it through a
// thunk and a pointer, and tests `unwinding` through another call, once per comparison.
//
// A comparator that faults or is cancelled sets `unwinding` and returns; the sort then
// puts every slot back exactly once (the slot being placed, the merge buffer) and
// leaves, as the runtime sort does, so unwinding drops each element once.
INSERTION_LIMIT Int := 12
// The frame pointer a fault trace walks through, as every function of the program has.
FP String := "nounwind uwtable \"frame-pointer\"=\"non-leaf\" \"disable-tail-calls\"=\"true\""

fn slot_size(ety &String) String {
	return f"ptrtoint (ptr getelementptr ({ety}, ptr null, i32 1) to i64)"
}

// `less`, `stop` and the insertion sort of one run.
fn emit_run_helpers(k, ety, gsym &String, var lines &List[String]) Void {
	lines.append(
		f"define internal i1 @.sless.{k}(ptr %env, ptr %pa, ptr %pb) alwaysinline \{"
	)
	lines.append(f"  %va = load {ety}, ptr %pa")
	lines.append(f"  %vb = load {ety}, ptr %pb")
	lines.append(f"  %r = call i64 {gsym}(ptr %env, {ety} %va, {ety} %vb)")
	lines.append("  %lt = icmp slt i64 %r, 0")
	lines.append("  ret i1 %lt")
	lines.append("}")
	lines.append(f"define internal i1 @.sstop.{k}(ptr %ubp) alwaysinline \{")
	lines.append("  %u = load i8, ptr %ubp")
	lines.append("  %s = icmp ne i8 %u, 0")
	lines.append("  ret i1 %s")
	lines.append("}")

	// Stable insertion sort of `n` slots; the slot being placed waits in `%spare`.
	lines.append(
		f"define internal void @.sins.{k}(ptr %items, ptr %spare, i64 %n, ptr %env, ptr %ubp) {FP} \{"
	)
	lines.append("entry:")
	lines.append("  br label %outer")
	lines.append("outer:")
	lines.append("  %i = phi i64 [ 1, %entry ], [ %i1, %next ]")
	lines.append("  %c = icmp ult i64 %i, %n")
	lines.append("  br i1 %c, label %place, label %done")
	lines.append("place:")
	lines.append(f"  %pi = getelementptr inbounds {ety}, ptr %items, i64 %i")
	lines.append(f"  %x = load {ety}, ptr %pi")
	lines.append(f"  store {ety} %x, ptr %spare")
	lines.append("  br label %inner")
	lines.append("inner:")
	lines.append("  %j = phi i64 [ %i, %place ], [ %jm, %shift ]")
	lines.append("  %jz = icmp eq i64 %j, 0")
	lines.append("  br i1 %jz, label %put, label %test")
	lines.append("test:")
	lines.append("  %jm = sub i64 %j, 1")
	lines.append(f"  %pj = getelementptr inbounds {ety}, ptr %items, i64 %jm")
	lines.append(f"  %lt = call i1 @.sless.{k}(ptr %env, ptr %spare, ptr %pj)")
	lines.append(f"  %st = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  %nst = xor i1 %st, true")
	lines.append("  %go = and i1 %lt, %nst")
	lines.append("  br i1 %go, label %shift, label %put")
	lines.append("shift:")
	lines.append(f"  %y = load {ety}, ptr %pj")
	lines.append(f"  %pjj = getelementptr inbounds {ety}, ptr %items, i64 %j")
	lines.append(f"  store {ety} %y, ptr %pjj")
	lines.append("  br label %inner")
	lines.append("put:")
	lines.append(f"  %pp = getelementptr inbounds {ety}, ptr %items, i64 %j")
	lines.append(f"  %xs = load {ety}, ptr %spare")
	lines.append(f"  store {ety} %xs, ptr %pp")
	lines.append(f"  %st2 = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  br i1 %st2, label %done, label %next")
	lines.append("next:")
	lines.append("  %i1 = add i64 %i, 1")
	lines.append("  br label %outer")
	lines.append("done:")
	lines.append("  ret void")
	lines.append("}")
}

// The copy of one slot: `dst[di] = src[si]`.
fn copy_slot(ety, tag, dst, di, src, si &String, var lines &List[String]) Void {
	lines.append(f"  %{tag}s = getelementptr inbounds {ety}, ptr {src}, i64 {si}")
	lines.append(f"  %{tag}d = getelementptr inbounds {ety}, ptr {dst}, i64 {di}")
	lines.append(f"  %{tag}v = load {ety}, ptr %{tag}s")
	lines.append(f"  store {ety} %{tag}v, ptr %{tag}d")
}

// Merges the sorted halves `items[0..mid)` and `items[mid..count)` from both ends at
// once through `buf`.
fn emit_merge_halves(k, ety &String, var lines &List[String]) Void {
	size := slot_size(ety)
	lines.append(
		f"define internal void @.smh.{k}(ptr %items, ptr %buf, i64 %count, i64 %mid, ptr %env, ptr %ubp) {FP} \{"
	)
	lines.append("entry:")
	lines.append(f"  %bytes = mul i64 %count, {size}")
	lines.append(
		"  call void @llvm.memcpy.p0.p0.i64(ptr %buf, ptr %items, i64 %bytes, i1 false)"
	)
	lines.append("  %half = lshr i64 %count, 1")
	lines.append("  br label %loop")
	lines.append("loop:")
	lines.append("  %k = phi i64 [ 0, %entry ], [ %k1, %d0 ]")
	lines.append("  %l = phi i64 [ 0, %entry ], [ %l1, %d0 ]")
	lines.append("  %le = phi i64 [ %mid, %entry ], [ %le2, %d0 ]")
	lines.append("  %r = phi i64 [ %mid, %entry ], [ %r1, %d0 ]")
	lines.append("  %re = phi i64 [ %count, %entry ], [ %re2, %d0 ]")
	lines.append("  %c = icmp ult i64 %k, %half")
	lines.append("  br i1 %c, label %a0, label %tail")
	lines.append("a0:")
	lines.append("  %lez = icmp eq i64 %l, %le")
	lines.append("  br i1 %lez, label %tr_yes, label %a1")
	lines.append("a1:")
	lines.append("  %rr = icmp ult i64 %r, %re")
	lines.append("  br i1 %rr, label %a2, label %tr_no")
	lines.append("a2:")
	lines.append(f"  %pr = getelementptr inbounds {ety}, ptr %buf, i64 %r")
	lines.append(f"  %pl = getelementptr inbounds {ety}, ptr %buf, i64 %l")
	lines.append(f"  %lt = call i1 @.sless.{k}(ptr %env, ptr %pr, ptr %pl)")
	lines.append("  br label %a3")
	lines.append("tr_yes:")
	lines.append("  br label %a3")
	lines.append("tr_no:")
	lines.append("  br label %a3")
	lines.append("a3:")
	lines.append("  %tr = phi i1 [ true, %tr_yes ], [ false, %tr_no ], [ %lt, %a2 ]")
	lines.append(f"  %st = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  br i1 %st, label %bail, label %b0")
	lines.append("b0:")
	lines.append("  %src = select i1 %tr, i64 %r, i64 %l")
	copy_slot(ety, "m1", "%items", "%k", "%buf", "%src", lines)
	lines.append("  %tri = zext i1 %tr to i64")
	lines.append("  %ntr = xor i1 %tr, true")
	lines.append("  %ntri = zext i1 %ntr to i64")
	lines.append("  %r1 = add i64 %r, %tri")
	lines.append("  %l1 = add i64 %l, %ntri")
	lines.append("  %rez = icmp eq i64 %re, %r1")
	lines.append("  br i1 %rez, label %tl_yes, label %c1")
	lines.append("c1:")
	lines.append("  %ll = icmp ult i64 %l1, %le")
	lines.append("  br i1 %ll, label %c2, label %tl_no")
	lines.append("c2:")
	lines.append("  %rem = sub i64 %re, 1")
	lines.append("  %lem = sub i64 %le, 1")
	lines.append(f"  %qa = getelementptr inbounds {ety}, ptr %buf, i64 %rem")
	lines.append(f"  %qb = getelementptr inbounds {ety}, ptr %buf, i64 %lem")
	lines.append(f"  %lt2 = call i1 @.sless.{k}(ptr %env, ptr %qa, ptr %qb)")
	lines.append("  br label %c3")
	lines.append("tl_yes:")
	lines.append("  br label %c3")
	lines.append("tl_no:")
	lines.append("  br label %c3")
	lines.append("c3:")
	lines.append("  %tl = phi i1 [ true, %tl_yes ], [ false, %tl_no ], [ %lt2, %c2 ]")
	lines.append(f"  %st2 = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  br i1 %st2, label %bail, label %d0")
	lines.append("d0:")
	lines.append("  %rem2 = sub i64 %re, 1")
	lines.append("  %lem2 = sub i64 %le, 1")
	lines.append("  %src2 = select i1 %tl, i64 %lem2, i64 %rem2")
	lines.append("  %cm = sub i64 %count, 1")
	lines.append("  %dst = sub i64 %cm, %k")
	copy_slot(ety, "m2", "%items", "%dst", "%buf", "%src2", lines)
	lines.append("  %tli = zext i1 %tl to i64")
	lines.append("  %ntl = xor i1 %tl, true")
	lines.append("  %ntli = zext i1 %ntl to i64")
	lines.append("  %le2 = sub i64 %le, %tli")
	lines.append("  %re2 = sub i64 %re, %ntli")
	lines.append("  %k1 = add i64 %k, 1")
	lines.append("  br label %loop")
	lines.append("tail:")
	lines.append("  %odd = and i64 %count, 1")
	lines.append("  %isodd = icmp ne i64 %odd, 0")
	lines.append("  br i1 %isodd, label %mid_copy, label %end")
	lines.append("mid_copy:")
	lines.append("  %lo = icmp ult i64 %l, %le")
	lines.append("  %sidx = select i1 %lo, i64 %l, i64 %r")
	copy_slot(ety, "m3", "%items", "%half", "%buf", "%sidx", lines)
	lines.append("  br label %end")
	lines.append("end:")
	lines.append("  ret void")
	lines.append("bail:")
	lines.append(
		"  call void @llvm.memcpy.p0.p0.i64(ptr %items, ptr %buf, i64 %bytes, i1 false)"
	)
	lines.append("  ret void")
	lines.append("}")
}

// The recursive merge sort of `count` slots, and the entry `@.sort.<k>(list, env)`.
fn emit_merge_sort(k, ety &String, var lines &List[String]) Void {
	lines.append(
		f"define internal void @.sms.{k}(ptr %items, ptr %buf, i64 %count, ptr %env, ptr %ubp) {FP} \{"
	)
	lines.append("entry:")
	lines.append(f"  %small = icmp ule i64 %count, {INSERTION_LIMIT}")
	lines.append("  br i1 %small, label %leaf, label %split")
	lines.append("leaf:")
	lines.append(
		f"  call void @.sins.{k}(ptr %items, ptr %buf, i64 %count, ptr %env, ptr %ubp)"
	)
	lines.append("  ret void")
	lines.append("split:")
	lines.append("  %mid = lshr i64 %count, 1")
	lines.append(
		f"  call void @.sms.{k}(ptr %items, ptr %buf, i64 %mid, ptr %env, ptr %ubp)"
	)
	lines.append(f"  %s1 = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  br i1 %s1, label %out, label %right")
	lines.append("right:")
	lines.append(f"  %ri = getelementptr inbounds {ety}, ptr %items, i64 %mid")
	lines.append(f"  %rb = getelementptr inbounds {ety}, ptr %buf, i64 %mid")
	lines.append("  %rc = sub i64 %count, %mid")
	lines.append(
		f"  call void @.sms.{k}(ptr %ri, ptr %rb, i64 %rc, ptr %env, ptr %ubp)"
	)
	lines.append(f"  %s2 = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  br i1 %s2, label %out, label %chk")
	lines.append("chk:")
	lines.append("  %mm = sub i64 %mid, 1")
	lines.append(f"  %pp = getelementptr inbounds {ety}, ptr %items, i64 %mm")
	lines.append(f"  %lt = call i1 @.sless.{k}(ptr %env, ptr %ri, ptr %pp)")
	lines.append(f"  %s3 = call i1 @.sstop.{k}(ptr %ubp)")
	lines.append("  %nst = xor i1 %s3, true")
	lines.append("  %need = and i1 %lt, %nst")
	lines.append("  br i1 %need, label %merge, label %out")
	lines.append("merge:")
	lines.append(
		f"  call void @.smh.{k}(ptr %items, ptr %buf, i64 %count, i64 %mid, ptr %env, ptr %ubp)"
	)
	lines.append("  ret void")
	lines.append("out:")
	lines.append("  ret void")
	lines.append("}")
}

// The helpers of the sort of element type `ety` by the closure code `gsym`, named by
// `k`.
// `entry_prelude` defines `%ubp` for `@.sort.<k>`. The scratch buffer comes from the
// allocator `alloc` and goes back to `release`: the module's own, so one heap serves
// it.
export fn emit_sort_functions(
	k, ety, gsym &String, entry_prelude &List[String], alloc, release &String,
	var lines &List[String]
) Void {
	emit_run_helpers(k, ety, gsym, lines)
	emit_merge_halves(k, ety, lines)
	emit_merge_sort(k, ety, lines)

	size := slot_size(ety)
	lines.append(f"define internal void @.sort.{k}(ptr %list, ptr %env) {FP} \{")
	lines.append("entry:")
	lines.extend(entry_prelude)
	lines.append("  %lv = load %MsList, ptr %list")
	lines.append("  %items = extractvalue %MsList %lv, 0")
	lines.append("  %n = extractvalue %MsList %lv, 1")
	lines.append("  %few = icmp ult i64 %n, 2")
	lines.append("  br i1 %few, label %done, label %go")
	lines.append("go:")
	lines.append(f"  %small = icmp ule i64 %n, {INSERTION_LIMIT}")
	lines.append("  br i1 %small, label %sm, label %big")
	lines.append("sm:")
	lines.append(f"  %sp = alloca {ety}")
	lines.append(
		f"  call void @.sins.{k}(ptr %items, ptr %sp, i64 %n, ptr %env, ptr %ubp)"
	)
	lines.append("  ret void")
	lines.append("big:")
	lines.append(f"  %bytes = mul i64 %n, {size}")
	lines.append(f"  %buf = call ptr @{alloc}(i64 %bytes)")
	lines.append(
		f"  call void @.sms.{k}(ptr %items, ptr %buf, i64 %n, ptr %env, ptr %ubp)"
	)
	lines.append(f"  call void @{release}(ptr %buf)")
	lines.append("  ret void")
	lines.append("done:")
	lines.append("  ret void")
	lines.append("}")
}
