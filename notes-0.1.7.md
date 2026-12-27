# CostTrace 0.1.7 - the build that ran on a real Windows machine

This one is different from every build before it: it was built, tested and run
on Windows by machine, not by hand and not by reasoning. The run is public
inside the repo, on every commit.

    costtrace idle 60

That is the only thing left to do. One command, one minute.

## What was wrong with 0.1.6, and what it was

**It stopped at 4.5 s whatever duration it was given.** Two checks ended a
recording when the *file on disk* reached the size cap: one in the recorder's
wait loop, one in the watchdog process that stops the trace if the recorder
dies. A trace file is not the size of its data, so those checks were true almost
as soon as the file existed. The file passed the 256 MB cap at about 4.5 s in
both of your runs, which is why both stopped there.

Both checks are gone. A recording now ends for four reasons and no others: the
duration, Ctrl+C, the data reaching the cap, or the deadline thread when the
normal stop never ran. The file size cannot end a recording; it is only ever
reported.

**The "data written" line never appeared.** Windows would not answer the session
query, because the query buffer had no room for the logger's name. The line was
guarded by "if there are numbers", so with no numbers it printed nothing at all.

Windows also does not report the kernel logger's buffer size, so there is no
honest byte count to print at stop time. The line now says the count is not
reported and points at the table below, which weighs the events themselves.

**The per-class table never appeared.** The counts were collected and then
handed to a result that the next call zeroes before filling, so they were wiped
before the report ran. They are handed over last now.

## What the Windows run shows

From the job log of the run that published this build:

    stopped after 10.2 s: traces\idle.etl
      buffers written: 15, events lost: 0, buffers lost: 0
      file on disk: 256.0 MB  (space the trace reserved, not the size of the data)
      stopped because the recording ran for the time it was asked for
      the last event in the file is at 8.2 s of the 10.2 s recorded; the rest was quiet
      the 10 s that was asked for was recorded

    Trace span 8.13 s    CPUs 2    CPU available 16,260.2 ms
    Events 15,849  (CSwitch 6,759, process 143, thread 1,524, image 6,852)
    Accounted for 16,257.3 ms of 16,260.2 ms available (100.0%)  OK

    What the events weigh
      CLASS           TYPE   EVENTS      BYTES      MB
      Image              3    6,772  1,274,650    1.22
      Thread            36    6,759    297,396    0.28
      ...
      all events            15,956  1,825,785    1.74
      file on disk                  268,435,456  256.00

So, in bytes: a ten second idle recording is about 1.8 MB of events in a file
Windows reserves 256 MB for. The file size was never the data, and the size cap
is now a file limit Windows itself enforces, not something this program measures.

The job fails if the accounting leaves 97 to 103 percent, if the recording does
not last the time it was asked for, or if the class table has no total. The
trace and the log are uploaded with every run.

## What was executed, and what was only reasoned about

Executed by machine, on windows-latest:

- MSVC build of the whole tool, from scratch.
- Both unit test programs, including the mocked sessions: a 320 MB file with
  1 MB/s of data and a 10 s request stops at 10.0 s; the same file with a 60 s
  request stops at 60.0 s; unreadable counters do not stop it early; data that
  really reaches the cap stops it and says so; Ctrl+C stops at 3.0 s.
- A real 10 s recording, then `probe`, `show` and `diff` on the file it produced.
- The checks above on that output.

Reasoned about, not executed: boot tracing (`boot-prep`, `boot-stop`), the GUI,
and behaviour on a machine that is busy rather than idle. Nothing on your
machine has been run by me at any point.

## Still broken

- Driver initialisation time during boot lands in the System process.
- No sampled stacks, so no per-function cost.
- Services sharing one svchost.exe cannot be separated.
- A process whose name is long shows digits glued to the end of it in the table.
