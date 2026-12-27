0.1.7 is the build to test. Three things were wrong in 0.1.6 and all three are
fixed. One command, 60 seconds:

    costtrace idle 60

Nothing else to try, and no other build tonight.

## 1. It stopped at 4.5 s whatever duration it was given

Two separate checks ended a recording when the *file on disk* reached the size
cap. A sequential trace file is bigger than the events in it, so both checks were
true almost immediately: a 61 s recording and a 10 s recording both died at the
same 4.5 s. One check was in the recorder's own wait loop, the other in the
watchdog process that stops the trace if the recorder dies.

Both are gone. A recording now ends for exactly four reasons: the duration was
reached, Ctrl+C, the data reached the cap, or the deadline thread gave up because
the normal stop did not run. The file size cannot end a recording at all, and the
code that decides this is now a small function with its own tests, so the rule is
checked by machine rather than by reading.

The likely reason the pool of buffers filled at 4.5 s: 65 buffers of 64 KB is
4 MB, and the session was allowed a maximum of 64 buffers. This build allows 256
buffers (16 MB) and prints buffers lost and events lost, so if the pool is the
limit the next report says so instead of leaving it to inference.

## 2. The "data written" line never appeared

The session query was given a buffer with no room for the logger name, which
Windows requires for a query, so it failed every time and the code that prints
the line had no numbers and stayed silent. Nothing printed the failure either.

Now the counters come from two places: the live session, and the trace file's own
header, which always has them once the file exists. If both fail the report says
"data written: unknown" instead of saying nothing.

## 3. The per-class table never appeared

The counts were collected while the file was read and then never handed to the
report, so the report had nothing to print and skipped the section. The counts
are now carried into the result, sorted by bytes, biggest first, and the section
also states what the byte column means: what each event weighs, not the size of
the file.

## What was executed, and what was only reasoned about

Executed on a Linux machine, no Windows involved:

- Six mocked sessions driven through the real stop function: a 320 MB file with
  1 MB/s of data and a 10 s duration stops at 10.0 s; the same file with a 60 s
  duration stops at 60.0 s; with the counters unreadable it still stops at 10.0 s
  and not on the file; data that really reaches the cap stops early and says so;
  Ctrl+C stops at 3.0 s; the deadline thread only wins when the normal stop never
  ran. All pass.
- The class table, rendered from a synthetic result: order by bytes, the total,
  the file line underneath, and no table at all when there are no counts.
- The attribution tests from 0.1.4 onward still pass.
- Compile-time assertions that the trace-properties structure matches the Windows
  SDK field for field on x64, so the settings cannot land in the wrong fields.

Reasoned about, not executed, because they need Windows: the session query with
its corrected buffer, the counters read from the file header, and the buffer pool
change. His run is their first test, which is why the report now prints enough to
tell those three apart.

## What the next report should show

    data written: N MB in N buffers of 64 KB (N MB/s), cap 256 MB
    events lost: N, buffers lost: N
    file on disk: N MB

    What the events weigh
      CLASS   TYPE   EVENTS   BYTES   MB
      ...

If buffers lost is above zero, the buffer pool is the limit and it gets raised
again. If the data is small and the file is large, the volume was never the
problem. Either way the per-class table says which events are worth their bytes,
and that is what decides which classes the recording keeps.

## Still broken

- Driver initialisation time during boot lands in the System process.
- No sampled stacks, so no per-function cost.
- Services sharing one svchost.exe cannot be separated.
