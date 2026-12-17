// conform: tags=stdlib-process,tier-io
// conform: phase=run
// Each child reports its own peak resident memory rather than the maximum across all
// children reaped by the parent (#7642).
import args, process_info, run, spawn from "@std/os/process.ms"

fn main() Void! {
	mode := args().first()

	if mode == "big" {
		buf := "x".repeat(67108864)
		if buf.length() == 0 { return error(Error("empty")) }

		return ok()
	}

	if mode == "small" { return ok() }

	exe := process_info()?.executable
	big := run(exe, ["big"]).wait()?
	small := run(exe, ["small"]).wait()?
	print(big.exit_code == 0 and small.exit_code == 0)
	print(big.max_resident_bytes >= 48000000)
	print(
		small.max_resident_bytes > 0
		and small.max_resident_bytes < big.max_resident_bytes / 2
	)

	sp_big := spawn(exe, ["big"])?
	code_big := sp_big.wait()?
	rss_big := sp_big.max_resident_bytes()
	sp_small := spawn(exe, ["small"])?
	code_small := sp_small.wait()?
	rss_small := sp_small.max_resident_bytes()
	print(code_big == 0 and code_small == 0)
	print(rss_big >= 48000000)
	print(rss_small > 0 and rss_small < rss_big / 2)
}
// expect-exit: 0
// expect-stdout: true
// expect-stdout: true
// expect-stdout: true
// expect-stdout: true
// expect-stdout: true
// expect-stdout: true
