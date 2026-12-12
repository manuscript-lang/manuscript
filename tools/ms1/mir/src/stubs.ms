// Stdlib stubs (`fn List.fill(...) { ... }`) the compiler has no lowering for have an
// empty body: a call that reached one would do nothing and the program would go on as
// if it had worked. A program that can call one is an error instead.
import MOP_CALL, MOP_CLOSURE, MirModule from "./mir.ms"

// The display names of the stubs reachable from the program's entry points.
export fn reachable_stubs(module &MirModule) List[String] {
	n := module.funcs.length()
	var seen = module.funcs.map(f => false)
	var queue = List[Int]()

	for fi in 0..n {
		f := module.funcs[fi]

		if f.exported or f.name == "main" {
			seen[fi] = true
			queue.append(fi.to_int_wrapping())
		}
	}

	for st in module.structs {
		for mf_id in st.iface_methods {
			mfi := mf_id.to_int()

			if mfi < n.to_int_wrapping() and not seen[mfi] {
				seen[mfi.to_uint64_wrapping()] = true
				queue.append(mfi)
			}
		}

		for df in st.field_default_funcs {
			dfi := df.to_int() - 1

			if dfi >= 0 and dfi < n.to_int_wrapping() and not seen[dfi] {
				seen[dfi.to_uint64_wrapping()] = true
				queue.append(dfi)
			}
		}

		for hf in [st.text_hook_fn, st.json_hook_fn, st.eq_hook_fn, st.hash_hook_fn] {
			hfi := hf.to_int() - 1

			if hfi >= 0 and hfi < n.to_int_wrapping() and not seen[hfi] {
				seen[hfi.to_uint64_wrapping()] = true
				queue.append(hfi)
			}
		}
	}

	for en in module.enums {
		for hf in [en.text_hook_fn, en.json_hook_fn, en.eq_hook_fn, en.hash_hook_fn] {
			hfi := hf.to_int() - 1

			if hfi >= 0 and hfi < n.to_int_wrapping() and not seen[hfi] {
				seen[hfi.to_uint64_wrapping()] = true
				queue.append(hfi)
			}
		}
	}

	var found = List[String]()
	var head = 0

	while head < queue.length().to_int_wrapping() {
		f := module.funcs[queue[head]]
		head += 1

		if f.is_stub {
			// `List__fill__M3` is the instance of `List.fill`.
			found.append(f.name.split("__M")[0].replace("__", "."))
			continue
		}

		for blk in f.blocks {
			for id in blk.insts {
				i := id.to_int()
				if f.ops[i] != MOP_CALL and f.ops[i] != MOP_CLOSURE { continue }

				target := f.a[i].to_int()

				if target < n.to_int_wrapping() and not seen[target] {
					seen[target.to_uint64_wrapping()] = true
					queue.append(target)
				}
			}
		}
	}

	return found
}
