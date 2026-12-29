# CostTrace 0.1.13 - a boot trace that covers the whole boot

The first real boot trace on a 4-core ThinkPad covered 72 seconds of a 106 second
boot. This release is about why, and what changed so it does not happen again.

## What was wrong

Windows Performance Recorder has two ways to hold a kernel trace while it runs:
in memory, or in a file. In memory, the trace stops the moment its buffer pool
is full. That is what the boot path was using, so it recorded the first 72
seconds of your boot and then quietly stopped, while the boot itself carried on
for another 34 seconds. The report was right to say INCOMPLETE: 68% of the
session could be accounted for, and 496,705 context switches arrived with no
known starting point.

The second thing wrong was quieter. CostTrace wrote its own recording profile
and asked Windows to use it for the boot trace. Windows refused that profile
every single time, on your machine and on the build machine, and the tool fell
back to Windows' built-in CPU profile. So the profile was never doing anything,
and the fallback is the path that was memory-only. You can see it in the
`boot-prep` output you pasted: "armed with the built-in CPU profile."

## What changed

- **The boot trace writes to a file as it fills.** `-filemode` on the boot
  trace, so buffers are flushed to disk during the boot instead of being held
  until the pool runs out. A whole boot is captured, not its first two thirds.
- **The custom profile is gone.** Windows' CPU profile records the same events
  this tool reads - process, thread, context switch, image, DPC and interrupt -
  and it is the profile Windows accepts. There is no longer a second thing that
  can fail in the dark and send you down a fallback without saying so.
- **`boot-prep` says what it armed**, one line, and nothing about a profile it
  did not use.
- **The window's boot button no longer shows an error after arming.** It treated
  the fallback as a failure, so arming a trace successfully popped an error box.

## What was run, and what was only reasoned about

Run on a real Windows machine (the build runner, Windows Server with the same
kernel tracing stack):

- The program builds with MSVC and with mingw.
- `boot-prep` arms the next boot and exits 0, and `stop` then cancels the armed
  boot trace. This proves the arming call is accepted and the cancel path
  clears it.
- Every idle recording case, the stop cases, the truncation and exit-code
  reporting, and the window self test, as in previous releases.

Not run, and cannot be run there:

- **A real boot on real hardware.** A runner cannot reboot itself. The proof of
  this fix is your next `boot-prep`, reboot, `boot-stop`: the report should say
  it covers the whole boot and the accounting should be near 100% instead of
  68%.
- How large the file gets over a full boot on your machine. Expect it to be
  larger than the 425 MB of the truncated one, since it now holds the whole
  boot. If it is very large, that is a size question to fix next, not a
  correctness one.

One thing to know about file mode: a boot trace now writes to disk while it
runs, so it is no longer bounded by a fixed buffer pool. `costtrace stop`
cancels an armed boot trace if you decide not to go through with the reboot.

The `C:\traces` folder from the last run can be deleted, along with the 425 MB
`boot.etl`, once you have looked at it.
