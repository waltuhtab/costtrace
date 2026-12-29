# CostTrace 0.1.12 - two lines that made a good run look suspicious

0.1.11 works. This fixes two things in its output, nothing else changed.

    costtrace            the window
    costtrace idle 60    a minute of recording

## The "session had already ended" line

On a complete 60 second recording the stop block said:

    the session had already ended on its own before the stop was asked for

That was true of every recording, because the kernel logger always reports as
gone by the time the stop lands. It is also the exact line that made the
truncated runs in 0.1.10 look normal, so printing it on a good run kept the
confusion alive. It now appears only when the recording actually fell short of
the time asked for, which is the only case where it means something.

## The buffer size

The stop block said "buffers of 64 KB", which was the size requested. Windows
reports something else: 312 KB on the machine that ran 0.1.11, 64 KB on the test
runner. It now says so:

    buffer bytes: 34.1 MB in 496 buffers of 312 KB (the size Windows reports,
    not the one requested), 0.57 MB/s, cap 256 MB

The byte figure is computed from what Windows reports, so it stays correct either
way.

## What was executed

Everything 0.1.11 proved still holds, re-run on this commit: the MSVC build, both
test programs, the window self test, and the full set of recordings (12 s, 60 s,
30 s under load, 30 s at the size cap, 30 s stopped from inside, 30 s killed from
outside with `logman stop`). The killed run still reports INCOMPLETE and exits
nonzero; the stop by hand and the size cap still report PARTIAL and exit 0. The
"already ended" line appears in exactly one log, the one that really was cut
short.

Reasoned about, not executed: the window closed with a mouse mid-recording, boot
tracing, and how the window looks at your DPI.
