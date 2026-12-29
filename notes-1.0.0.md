# CostTrace 1.0.0

CostTrace tells you what Windows spent its time on, in milliseconds, ranked: per process, per service, per driver, for a period of idle or for a whole boot. This is the first release meant for someone who has never seen it before.

## What you get

One file, `costtrace.exe`. No installer, no .NET, no Windows ADK, nothing to configure. Put it somewhere and run it from an administrator prompt.

```
costtrace idle 60
```

records a minute of the machine, then prints the processes that used it, the services inside them, the drivers that spent time in interrupt handlers, and a line that says how much of the machine's time the table actually accounts for. If that line does not say `OK`, do not trust the table; the tool says so itself rather than showing numbers it cannot vouch for.

To record a boot instead:

```
costtrace boot-prep
shutdown /r /t 0
costtrace boot-stop C:\traces\boot.etl
```

And to measure whether a change helped:

```
costtrace diff before.etl after.etl
```

The diff shows each process's time before and after, the delta, the percentage, and a per-second figure that stays comparable if the two recordings are not the same length. It warns when they are not.

## Why the numbers are exact

CPU time is attributed from context switch events, not from sampling. Every switch has a timestamp and names the thread that stopped and the thread that started, so the time between them is time that thread really ran. Summed per thread and grouped by process, that is exact CPU time; idle is tracked the same way, so the rows plus idle tile the whole timeline, and the check line proves it.

## What changed in this release

- **Boot traces cover the whole boot.** A boot trace is written to a file as its buffers fill, instead of being held in memory until the buffer pool runs out. The first real boot trace covered 72 s of a 106 s boot; the same machine now records 221.93 s of a 222.09 s session at 100.0% accounted.
- **The diff warns about recordings of different lengths** and prints a per-second column, plus each trace's own accounting figure in its header. Comparing a 13.29 s recording against a 12.47 s one as raw milliseconds is a wrong answer that looks right.
- **Event classes this tool does not decode are named and marked.** They are resolved against the provider table on the machine, marked `?` in the table, and listed with their provider GUID and event id, with a line saying those events do not feed the times in the report.
- **The window's boot button no longer reports a failure after arming successfully.**
- Recording, reading, probing and the window all still work the way they did, and are covered by the automated Windows run on every commit.

## Known limitations

- Boot tracing has been verified on one machine (a 4-core Windows 10 laptop), not on a second.
- A boot trace is large: 1.5 GB for one boot. Windows sets no ceiling on it, so the size is reported and the file is deleted by hand.
- Closing the window mid-recording is exercised by automated tests, not by a person clicking it.
- The window has been seen at one screen scaling factor only.
- Driver DPC/ISR names are matched against the machine doing the analysis, so analysing another machine's idle trace gives wrong driver names.
- Not implemented: driver initialisation time during boot, per-function sampled stacks, and splitting services that share one process.

## Requirements

Windows 10 or Windows 11, x64. Administrator rights to record, none to read. Nothing else.

MIT licensed.
