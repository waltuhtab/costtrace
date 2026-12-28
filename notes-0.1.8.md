# CostTrace 0.1.8 - the recording now covers the whole time you ask for

0.1.7 stopped writing events about four seconds in. This one does not. The cause
was the size limit I put on the trace file, and the fix is to stop asking for
one.

    costtrace idle 60

## What was wrong

Every run of 0.1.7 recorded only the first few seconds of events: 4.3 s of a
61 s recording on your laptop, 8.3 s of a 12 s one on the test machine. The
session ran for the full time and the file existed, but nothing new reached it.

To find it, the same machine recorded twice with only one setting changed: a
256 MB limit on the trace file, and none.

    with a 256 MB limit : events stop at 8.4 s, 16 buffers written, 1 lost
    with no limit       : events run to 12.7 s of a 12.6 s recording, 23 buffers
                          written, none lost, accounting 99.9%

So Windows was the one stopping: given a file size limit, it stops handing
buffers to the file long before the limit is reached. Nothing in this program was
ending the recording, which is why removing the file-size checks in 0.1.7 did not
help.

## What changed

- No file size limit is asked for by default. Windows sizes the file itself (it
  reserves between 320 and 432 MB on the machines seen so far) and keeps writing
  for the whole recording.
- `--file-limit N` still exists for anyone who wants it, and the release notes
  say plainly that it can cut a recording short.
- The recorder watches the buffer count while it runs. If nothing is written for
  five seconds it says so immediately, and the stop block reports when writing
  stopped and whether the session was still alive when it was asked to stop. A
  silent four second recording cannot happen again without being reported.

## What the run shows

    recording 12 s of idle
      file limit: 0 MB (none asked for; Windows picks the file size)
    stopped after 12.6 s
      buffers written: 23, events lost: 0, buffers lost: 0
      the last event in the file is at 12.7 s of the 12.6 s recorded
      the 12 s that was asked for was recorded
    Trace span 12.39 s    CPUs 2
    Events 24,206  (CSwitch 9,904, process 143, thread 1,499, image 6,939)
    Accounted for 24,749.6 ms of 24,775.8 ms available (99.9%)  OK

## What was executed, and what was only reasoned about

Executed by machine on windows-latest, on the commit this build came from: MSVC
build, both unit test programs, two real recordings (with and without a file
limit), `probe`, `show` and `diff` on the file, and the checks that the events
cover the whole recording, that accounting is between 97 and 103 percent, and
that both tables are present.

Reasoned about, not executed: your laptop, which is where the 4.3 s figure came
from, and boot tracing, which still has not been run anywhere.

## Still to do

- The GUI: it will become the default when the tool runs with no arguments, keep
  the CLI for any argument, expose the same options, and get an About window.
- Boot driver initialisation time still lands in the System process.
- No sampled stacks, so no per-function cost.
- Services sharing one svchost.exe cannot be separated.
