# CostTrace

What Windows is actually spending its time on, in milliseconds, from an ETW trace of a boot or of a minute of idle. One native executable. No installer, no .NET, no Windows ADK.

```
  #  PROCESS                    PID     CPU ms    TOTAL     BUSY   SWITCHES  SERVICES
  1  svchost.exe               1024   12,404.1    24.1%    61.2%     88,204  Dnscache,Dhcp
  2  MsMpEng.exe               2216    3,118.0     6.1%    15.4%     22,910  WinDefend
  3  dwm.exe                   1180    1,902.4     3.7%     9.4%     12,441  -
     IDLE                                33,900.2    65.9%
     BUSY (all processes)                17,509.6
Accounted for 51,409.8 ms of 51,440.0 ms available (99.9%)  OK
```

## What it does

- **Records** a trace of a period of idle (`costtrace idle 60`) or of the next boot (`costtrace boot-prep`, reboot, `costtrace boot-stop boot.etl`).
- **Attributes** the time to processes, to the services running inside them, and to drivers (DPC and interrupt time).
- **Prints** a ranked table with milliseconds and percentages, plus a check line that says how much of the machine's time the table actually accounts for.
- **Diffs** two traces, so a before/after comparison is one command: `costtrace diff before.etl after.etl`.
- **Shows the same thing in a window** (`costtrace gui`): a list view and four buttons, stock Win32 controls, no framework.

## Why the numbers add up

CPU time here is not sampled and not estimated. Every context switch event names the thread that stopped running and the thread that started, with a timestamp, so the gap between a thread's switch-in and its switch-out is time that thread really used. Summing that per thread and grouping by process gives exact CPU time per process. Idle is tracked per processor the same way, so the process rows plus idle tile the whole timeline.

That gives a property worth having: the table has to add up. CostTrace prints how much of `wall time x processors` it accounted for, and says `OUT OF RANGE` instead of showing a table it cannot vouch for. A mis-parsed trace fails loudly instead of looking plausible.

## What already exists, and what this adds

Everything here is built on Windows' own event tracing, and several tools already read those traces. This is what they are, and where CostTrace is different.

| Tool | What it is | Where it stops |
| --- | --- | --- |
| Windows Performance Recorder (`wpr.exe`) | Records traces. Ships inside Windows 10, so no ADK is needed to record. | Records only; it does not answer anything. |
| Windows Performance Analyzer (WPA) | The deep analyser. GUI, graphs, boot phases, per-process and per-driver tables. In the Windows ADK, also a Store app. | An expert GUI. Reading it takes days, and it is not scriptable into a one-line answer or a diff. |
| `xperf` | The old command line for the same engine, in the ADK. `xperf -a dumper` dumps raw events as CSV. | Raw events, or a CSV you then have to aggregate yourself. Deprecated in favour of WPR/WPA. |
| PerfView (MIT, Microsoft) | Sampling profiler with a "By Name" exclusive-cost view. | Needs .NET. Sampling, not exact per-process CPU. Oriented to .NET stacks. |
| ETWAnalyzer (MIT, Siemens Healthineers) | Command line ETW queries including `-dump CPU`, which prints CPU per process and per method, plus diffs. The closest thing to this tool. | Needs .NET. Two-step (extract, then dump). A 30-command Swiss army knife: no boot-phase view, no service or driver attribution, and no self-check on the arithmetic. |
| Autoruns (Sysinternals) | Inventory of everything that starts automatically. | No timings at all. Tells you what loads, not what costs. |
| Process Monitor (Sysinternals) | Live log of file, registry and network operations with durations. | A firehose of individual events, not a ranking, and no CPU time. |

So the ranked-table idea is not new, and this tool does not pretend otherwise. What is new here is the packaging and the two things the others do not do: a single native exe with no runtime and no ADK, and a table that proves its own arithmetic. Recording a boot trace uses the in-box `wpr.exe` (it is the only sane way to arm an autologger), and every byte of the analysis is CostTrace's own.

## Commands

```
costtrace idle [seconds] [-o file.etl] [--top N] [--csv]
costtrace show <file.etl> [--top N] [--csv]
costtrace probe <file.etl>
costtrace diff <before.etl> <after.etl> [--top N] [--csv]
costtrace boot-prep
costtrace boot-stop <file.etl> [--top N] [--csv]
costtrace stop
costtrace gui
```

A boot trace, start to finish, in an administrator Command Prompt:

```
costtrace boot-prep
shutdown /r /t 0
costtrace boot-stop C:\traces\boot.etl
```

Recording needs an administrator prompt. Reading a trace does not.

## Reading the table

- **CPU ms** - CPU time attributed to the process, across all its threads.
- **TOTAL** - share of the whole machine's capacity over the trace (all processors).
- **BUSY** - share of the time that was not idle. This is the "who is eating my machine" column.
- **SWITCHES** - context switches into that process. A high number with low CPU means a lot of short wake-ups.
- **SERVICES** - the services hosted in that process, from the local service database. Several services in one `svchost.exe` cannot be told apart from a trace, so they are listed together and marked `(+N in this process)`.
- **DPC/ISR by driver** - time the kernel spent in driver code on behalf of interrupts and deferred procedure calls. It is already inside the process rows above (whoever was running when the interrupt arrived), so it is a breakdown, not an addition.

  An idle trace contains no kernel image load events, because the drivers were all loaded long before the trace began, so the routine addresses in those events are matched against the live driver list from `EnumDeviceDrivers` on the machine doing the analysis. That is the machine that recorded, so the addresses line up. Analysing a trace from a different machine, or from an earlier boot, will give wrong driver names; the trace's own image events are used first when it has them, as a boot trace does.

## If a trace does not parse

`costtrace probe <file.etl>` says what a trace actually contains: the event
classes inside it, how many of each, their payload sizes, and whether it has
the context switch events the ranking needs. It is the first thing to run on a
trace that produces an empty or wrong table, because it answers "is this the
wrong trace" and "is the decoder looking for the wrong thing" in one line.

## It cannot fill your disk

A trace session outlives the process that started it, so a recording that is
interrupted can keep writing after the tool itself is gone. 0.1.1 had exactly
that bug: it turned off Ctrl+C processing itself, and it wrote in a file mode
with no size limit, so a killed recording kept growing until the disk filled.
0.1.2 makes that impossible:

- The idle trace is written in sequential mode, so the file holds every event
  and its size is the real data (about 24 MB for a minute of idle).
- The size cap (256 MB by default, `--max-mb N` to change) is enforced by
  polling the file every 200 ms and stopping the session at it. The cap has a
  floor of 8 MB and a hard ceiling of 2048 MB and cannot be switched off; ask
  for something outside that range and it clamps, and says so.
- A watchdog thread stops the session at the deadline whatever the main thread
  is doing, and a separate watchdog process outlives the recorder: if CostTrace
  is killed, its window closed, or it wedges, the watchdog process stops the
  session. That is the layer that covers a process dying without running any
  cleanup, which is how a trace once grew to 4 GB.
- Ctrl+C, closing the window, logging off and shutting down all stop the
  session, and the tool then asks Windows to confirm it is really gone.
- `costtrace stop` stops any session left running and cancels an armed boot
  trace. It is the one command to run if a recording was interrupted.
- The boot trace is recorded into a fixed memory buffer rather than a file, so a
  boot trace nobody stops stops recording when the buffer fills instead of
  growing on disk.
- Recording prints the cap, the bytes the session actually flushed (from the
  session's own counter), the events lost, and the file on disk, as separate
  numbers, so a reserved file size can never be mistaken for data again.
- Every report ends with a "what the events weigh" table: every event class in
  the file with its count and its bytes, next to the file size. That is how to
  find which class is expensive without guessing.
- Reading a trace refuses anything over 2560 MB unless `--force` is passed, and
  a recording shorter than the time asked for is reported as INCOMPLETE at the
  top of the report, in the CSV and in the window, and the command exits nonzero.
- A trace whose events cover less than half of the session they came from is
  called out in the report: a table from the remainder would be wrong in a way
  nobody could see. The report always prints what the trace covers next to what
  the session lasted.

Circular file mode was tried first and was wrong: the ring is bounded by the
buffer pool, not by the file size, so a 256 MB file held only the last 3 seconds
of a 61 second session. Sequential mode is why the numbers now match the data.

## Requirements

- Windows 10 or Windows 11, x64. They share one NT version, so one build covers both.
- Administrator rights to record. None to read.
- Nothing else. `wpr.exe` comes with Windows.

## Build

With MSVC, from a "x64 Native Tools Command Prompt":

```
build.bat
```

With MinGW-w64:

```
build-mingw.bat
```

The output is `build\costtrace.exe`, statically linked, around 200 KB.

## Status

Version 0.1.12. Honest about what is and is not proven:

- The attribution engine (`src/core.c`) is covered by `tests/test_core.c`, which builds a synthetic timeline with a known answer and checks it. Run it with `build.bat test`.
- The Windows layer has run on a real machine, several times. The accounting line read 99.9% on one run (259,834 ms of 259,995 ms available on 4 CPUs over 65 s), which is the check that makes the table trustworthy.
- Driver attribution has run on a real machine: storage and graphics drivers came out on top with the right millisecond counts, matched from the live driver list.
- What has not worked yet is the recording mode itself: a circular trace kept only 3 seconds of a 61 second session. Sequential mode replaced it in 0.1.5, and the analysis now refuses a trace that is missing most of its events.
- `costtrace probe <file.etl>` is there for exactly this: it says what a trace contains and whether the decoder is looking for the right thing, so a bad run is diagnosable in one line.
- Driver DPC and interrupt time is attributed per driver image, resolved against the live driver list when the trace has no kernel image events of its own.
- **Not done yet:** driver *initialisation* time during boot (it still lands in the System process, because it runs on a thread), sampled stacks for per-function cost, and splitting services that share one process.

## Layout

```
src/core.c       attribution, tables, diff, text (no OS calls, testable anywhere)
src/etw.c        recording and ETW decoding
src/services.c   service names for processes and drivers
src/main.c       command line
src/gui.c        Win32 window over the same code
tests/           synthetic-trace checks for the arithmetic
tools/           icon generator (SVG-free, pure PIL, redraws every size)
assets/          icon, previews, version resource
```

MIT licensed.
