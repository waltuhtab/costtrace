# CostTrace 0.1.10 - the file is a sane size, the About box is a Windows one, and the audit

Four things in one build: the size of the trace file, the About window, a wider
window when it opens, and a set of bugs found by reading the whole program.

    costtrace            the window
    costtrace idle 60    a minute of recording

## The trace file has a size again

0.1.9 asked Windows for no file size at all, and Windows answered by reserving
3920 MB for a one minute idle recording, then this program refused to read the
file it had just written.

The file size is now derived from the recording: 64 MB plus 32 MB for every
second asked for, capped at 2048 MB. A minute gets 1984 MB. That number is far
above the data (a minute of idle is a few megabytes) and low enough to be a real
ceiling.

It also has to be above what Windows would reserve by itself, because a limit
that is too small makes Windows stop writing early. On the test machine, 21 MB
per second of recording cut a 12 second run short at 8.2 s, while 40 MB per
second covered the whole of it.

If a recording does stop writing early for that reason, the program notices
within five seconds and records again with no limit rather than handing back a
short trace. The file will be large in that case, and the output says so.

The pre-read size check now allows up to 2560 MB, so anything this program
records can always be read back without `--force`.

## The About box

A small dialog in the shape Windows applications use: the CostTrace icon, the
name in a heavier font, the version, what the program does, the copyright, the
MIT licence, the source address, and one OK button. Centred on the window, closed
with OK, Escape or the close button.

## The window opens wider

1240 by 700 instead of 1024 by 640, so the toolbar and the process columns fit
without resizing first.

## What the audit found, and what is fixed

Reading the whole program end to end turned up these. All are fixed:

- An output path longer than 1024 characters was copied into a 1024 character
  buffer with no length check. It is refused now.
- `costtrace idle 999999999` was taken at its word: a thirty-one year recording.
  A day is the limit now, and the output says it was clamped.
- `--top 1000000` printed a million rows. A thousand now.
- The window made a job for every record, open, compare and probe, and never
  freed the last one, so results accumulated for as long as the window stayed
  open. The previous job is freed when the next starts.
- The watchdog's command line had room for 1400 characters but carried a program
  path plus a trace path of up to 1024, so it could be cut in half.
- Nothing ever deleted recorded traces. Each reserves hundreds of megabytes, so a
  week of use would fill a laptop. `costtrace clean [days]` deletes them.

Found and deliberately left alone:

- `costtrace stop` stops the kernel logger whoever started it. That is what makes
  it useful after a crash, and it is documented, but it will also stop another
  tool's trace.
- The process table shows a long process name with digits glued to the end. It is
  cosmetic and I have not found the cause.
- Two traces are read fully into memory only as far as the results need; nothing
  else grows without bound, but a trace of several gigabytes takes a while.

## What was executed, and what was only reasoned about

Executed by machine on windows-latest, on the commit this build came from:

- MSVC build and both unit test programs.
- The window self test: the twelve controls, the About box and its eight parts,
  and the version read back out of the About box.
- The real program started with no arguments, left running four seconds, still
  open, then killed. The command line with `help` still answers.
- Four real recordings: 12 s with no limit, 12 s with a 256 MB limit, 12 s with a
  480 MB limit, and a full 60 s with the derived limit. The minute covered 60.7 s
  of events in a 1936 MB file, and `show` read it back.

Reasoned about, not executed: what the window and the About box look like to a
person. Nobody has looked at this build. Boot tracing is still unrun.

## Still broken

- Boot driver initialisation time lands in the System process.
- No sampled stacks, so no per-function cost.
- Services sharing one svchost.exe cannot be separated.
