<p align="center">
  <img src="assets/icon-128.png" width="128" height="128" alt="CostTrace: a stopwatch">
</p>

# CostTrace

**What Windows actually spent its time on, in milliseconds, ranked by process, service and driver, from an ETW trace of a boot or of a minute of idle.** One native executable. No installer, no .NET, no Windows ADK.

[![Windows build and run](https://github.com/waltuhtab/costtrace/actions/workflows/windows.yml/badge.svg)](https://github.com/waltuhtab/costtrace/actions/workflows/windows.yml)

One boot of a Windows 10 laptop, ranked:

```
CPU time by process
  #  PROCESS                                PID       CPU ms    TOTAL     BUSY   SWITCHES  SERVICES
  1  explorer.exe                          4321     133,403.2    15.0%    20.3%    412,908  -
  2  MsMpEng.exe                           2216     100,889.4    11.3%    15.4%    190,441  WinDefend
  3  System                                   4      74,059.7     8.3%    11.3%    330,215  -
  4  dwm.exe                               1180      68,256.1     7.7%    10.4%    188,772  -
     IDLE                                           581,102.0    65.3%
     BUSY (all processes)                            88,879.3

Accounted for 669,981.3 ms of 669,978.0 ms available (100.0%)  OK
```

## Install

Download **[costtrace.exe](../../releases/latest)** and put it anywhere. That is the whole installation: one statically linked executable, no runtime, no dependencies, no registry footprint, nothing to uninstall. Delete the file when you are done.

Recording needs an administrator prompt, because Windows requires one for kernel tracing. Reading a trace does not.

## The problem it solves

Windows will happily tell you what is running. It will not tell you what that costs. When a machine takes two minutes to reach a usable desktop, or sits at 30% CPU with nothing on screen, the answer is spread across Task Manager, Resource Monitor, Autoruns, the Event Viewer and a performance trace that needs a professional tool to read.

CostTrace answers one question with one command: **which processes, services and drivers used this machine's time, in milliseconds, ranked.** For a period of idle or for a whole boot. It shows its own arithmetic so the answer can be checked, and it compares two recordings so a change can be measured instead of guessed.

## Quick start

In an administrator Command Prompt or PowerShell, record one minute and read it:

```
costtrace idle 60
```

That records a minute, writes it to a file and prints the table above. To keep the trace and read it again later:

```
costtrace idle 60 -o minute.etl
costtrace show minute.etl
```

To record the next boot:

```
costtrace boot-prep
shutdown /r /t 0
costtrace boot-stop C:\traces\boot.etl
```

`boot-prep` arms the trace and tells you to reboot. After the reboot, `boot-stop` saves the trace and ranks it: which processes, services and drivers spent the boot's time. If you decide not to reboot, `costtrace stop` cancels it.

## Commands

| Command | What it does |
| --- | --- |
| `costtrace idle [seconds] [-o file.etl]` | Record N seconds (default 60) of this machine, then rank the cost. |
| `costtrace show <file.etl>` | Rank a trace you already have. |
| `costtrace diff <before.etl> <after.etl>` | Compare two recordings: what got cheaper, what got worse. |
| `costtrace probe <file.etl>` | Say what is actually inside a trace, class by class, and whether it has the events the ranking needs. |
| `costtrace boot-prep` | Arm the next boot, then reboot. |
| `costtrace boot-stop <file.etl>` | Save the boot trace after the reboot and rank it. |
| `costtrace stop` | Stop a session left running and cancel an armed boot trace. |
| `costtrace clean [days]` | Delete the traces this tool recorded, older than N days (default: all). |
| `costtrace gui` | The same thing in a plain Win32 window. |

`--top N` limits the rows, `--csv` prints CSV instead of a table, `--max-mb N` sets the recording's size limit (8 to 2048 MB, default 256), and `--force` reads a trace larger than 2560 MB. `costtrace --help` prints the same list, and `costtrace <command> --help` explains one command.

## Where the numbers come from

CPU time here is not sampled and not estimated. Windows emits a **context switch** event every time a processor stops running one thread and starts another, with a timestamp. The gap between a thread's switch-in and its switch-out is time that thread really used. Summing that per thread and grouping by process gives exact CPU time per process, and the same method tracks idle per processor, so the process rows plus idle tile the whole timeline.

This is why the table has to add up, and why it is worth more than a sampling profiler for a question like "what did this boot spend its time on": sampling estimates, and misses short work entirely.

Every report ends with a check line:

```
Accounted for 51,409.8 ms of 51,440.0 ms available (99.9%)  OK
```

`available` is the trace's own span multiplied by the number of processors. If the tool accounted for between 97% and 103% of it, the table is trustworthy and says `OK`. If it did not, it says `OUT OF RANGE` and tells you not to trust the table, because a trace that does not add up is a trace that was misread, and a plausible-looking wrong number is worse than no number.

## Reading the table

| Column | What it means |
| --- | --- |
| CPU ms | CPU time attributed to the process, across all its threads. |
| TOTAL | Share of the whole machine's capacity over the trace, all processors together. |
| BUSY | Share of the time that was not idle. This is the "who is eating my machine" column. |
| SWITCHES | Context switches into the process. High switches with low CPU means a lot of short wake-ups, which is its own kind of cost. |
| SERVICES | The services hosted in that process, read from the local service database. Several services in one `svchost.exe` cannot be told apart from a trace, so they are listed together and marked `(+N in this process)`. |

Below the process table there is a **DPC/ISR by driver** table: time the kernel spent in driver code for interrupts and deferred procedure calls. That time is already inside the process rows (whoever was running when the interrupt arrived), so it is a breakdown of the rows, not an addition to them.

The last table, **What the events weigh**, lists every event class in the file with its count and bytes, next to the file size. It answers "what is actually in this trace", which is the question to ask when a report looks wrong. A class this tool does not decode is marked `?` and listed with its provider GUID and event id; those events are counted but do not feed the times in the report.

## When a recording did not get everything

A recording can end four ways, and the report always says which:

- **complete** - `the 12 s that was asked for was recorded`.
- **INCOMPLETE** - the trace holds less time than the session lasted. The report prints `Coverage: these events span 71.99 s of a 105.88 s session <-- INCOMPLETE` at the top, the CSV says it too, the window shows it, and the command exits nonzero. This is the state that catches a trace that stopped early: a table from the remainder would be wrong in a way nobody could see.
- **PARTIAL, stopped by hand** - you pressed Ctrl+C, closed the window, or ran `costtrace stop`.
- **PARTIAL, stopped at the size cap** - the recording reached `--max-mb` and stopped itself. The cap is 256 MB by default, settable from 8 to 2048 MB, and cannot be switched off.

`costtrace probe <file.etl>` answers the other question, "what is in this file at all": every event class it holds, how many of each, their payload sizes, and whether it has the context switch events a ranking needs. It is the first thing to run on a trace that produces an empty or strange table.

## Comparing two recordings

```
costtrace diff before.etl after.etl
```

The diff pairs processes by name, shows each one's time before and after with the delta and the percentage change, and orders the rows by how much they moved. A process that only appears in the second trace is marked `new`.

Two things it checks, because a before/after comparison is easy to get wrong:

- **The recordings must be the same length.** A longer recording has more time to spend, so raw milliseconds are not comparable. If the two spans differ by more than 2%, the diff says so at the top, and every row also carries a **per-second** figure, which is comparable whatever the lengths are.
- **Both recordings must pass their own accounting check.** Each trace's accounted figure is printed in the diff header, and if either is out of range the diff tells you that you are comparing against a number this tool cannot vouch for.

`--csv` gives the same numbers as `process,before_ms,after_ms,delta_ms,change_pct,before_ms_per_s,after_ms_per_s` for a spreadsheet.

## The window

`costtrace gui` opens the same thing as a plain Win32 window: a list view of the ranked table and four buttons (record, open, save, arm the next boot). Stock controls, no framework, no theming, no tray icon. It is a thin shell over the same code the command line runs.

## What already exists, and what this adds

Everything here is built on Windows' own event tracing, and several tools already read those traces. This is what they are, and where CostTrace is different.

| Tool | What it is | Where it stops |
| --- | --- | --- |
| Windows Performance Recorder (`wpr.exe`) | Records traces. Ships inside Windows 10 and 11, so no ADK is needed. | Records only; it does not answer anything. |
| Windows Performance Analyzer (WPA) | The deep analyser. GUI, graphs, boot phases, per-process and per-driver tables. In the Windows ADK, also a Store app. | An expert GUI. Reading it takes days, and it is not scriptable into a one-line answer or a diff. |
| `xperf` | The old command line for the same engine, in the ADK. `xperf -a dumper` dumps raw events as CSV. | Raw events, or a CSV you then have to aggregate yourself. Deprecated in favour of WPR/WPA. |
| PerfView (MIT, Microsoft) | Sampling profiler with a "By Name" exclusive-cost view. | Needs .NET. Sampling, not exact per-process CPU. Oriented to .NET stacks. |
| ETWAnalyzer (MIT, Siemens Healthineers) | Command line ETW queries including `-dump CPU`, which prints CPU per process and per method, plus diffs. The closest thing to this tool. | Needs .NET. Two-step (extract, then dump). A 30-command Swiss army knife: no boot-phase view, no service or driver attribution, and no self-check on the arithmetic. |
| Autoruns (Sysinternals) | Inventory of everything that starts automatically. | No timings at all. Tells you what loads, not what costs. |
| Process Monitor (Sysinternals) | Live log of file, registry and network operations with durations. | A firehose of individual events, not a ranking, and no CPU time. |

The ranked-table idea is not new and this tool does not pretend otherwise. What it adds is the packaging and two things the others do not do: a single native executable with no runtime and no ADK, and a table that proves its own arithmetic. Arming a boot trace uses the in-box `wpr.exe`, because an autologger is the only sane way to record a boot; every byte of the analysis is CostTrace's own.

## Known limitations

Honest list of what this does not do, and what has not been proven:

- **Boot tracing has been verified on one machine.** A 4-core Windows 10 laptop is the only machine a boot trace has been read on end to end. It covered 221.93 s of a 222.09 s session at 100.0% accounted, but a second machine has not been tried.
- **A boot trace is large and nothing caps it.** A whole boot wrote 1.5 GB. Windows sets no ceiling on a boot trace, so the file size is reported and the file is deleted by hand; `costtrace stop` cancels an armed trace if you change your mind. The size cap described above applies to `costtrace idle` recordings, not to boot traces.
- **Closing the window mid-recording** stops the session through the same path as Ctrl+C, but that path has only been exercised by automated tests, not by a person clicking the close button on a real machine.
- **Screen scaling.** The window has been looked at on one display at one scaling factor. Other DPIs and multi-monitor setups are untested, and it is a plain fixed-size window, not a scalable layout.
- **Analysing a trace from another machine** gives wrong driver names for DPC/ISR time, because the routine addresses are matched against the live driver list of the machine doing the analysis. Boot traces carry their own image events and are not affected.
- **Not implemented:** driver *initialisation* time during boot (it still lands in the System process, because it runs on a thread), sampled stacks for per-function cost, and splitting services that share one process.
- **Read the numbers as CPU time.** This measures how much time a process used, not why, and not what it was waiting for.

## Requirements

- Windows 10 or Windows 11, x64. They share one NT version, so one build covers both.
- Administrator rights to record. None to read.
- Nothing else. `wpr.exe` comes with Windows.

## Build

With MSVC, from an "x64 Native Tools Command Prompt":

```
build.bat
```

With MinGW-w64:

```
build-mingw.bat
```

The output is `build\costtrace.exe`, statically linked, around 370 KB. The arithmetic is covered by `tests/`, which builds a synthetic trace with a known answer and checks it; `build.bat test` runs it.

## Layout

```
src/core.c       attribution, tables, diff, text (no OS calls, testable anywhere)
src/etw.c        recording and ETW decoding
src/services.c   service names for processes and drivers
src/main.c       command line
src/gui.c        Win32 window over the same code
tests/           synthetic-trace checks for the arithmetic
tools/           icon generator
assets/          icon, previews, version resource
```

## Licence

MIT. See [LICENSE](LICENSE).
