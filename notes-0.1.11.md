# CostTrace 0.1.11 - recording is stable, and a short recording says so

This is the build to run. 0.1.10 could lose half a recording and call the rest
quiet. This one either records the whole time or tells you it did not, in the
report, in the CSV, in the window, and in the exit code.

    costtrace            the window
    costtrace idle 60    a minute of recording

## The cause of everything, and it was one line

`EVENT_TRACE_PROPERTIES.BufferSize` is in **kilobytes**. The code set it to
`64 * 1024`, which asks Windows for a **64 MB** buffer. Windows caps a buffer at
16 MB, so every one-second flush wrote a nearly empty 16 MB buffer, the file
filled with padding, it reached the size limit, and Windows ended the session.

Every file size from the last four releases is a whole number of those buffers:
256 MB is 16 buffers, 368 MB is 23, 1984 MB is 124, 3920 MB is 245. The same 60
second recording, before and after:

    before: 1984 MB file, events stop at 31.7 s
    after : 10.2 MB file, last event at 60.2 s, 100.0% accounted

Twelve second runs now make 4 to 6 MB files, and a 30 second run under CPU load
made 7.2 MB with 195,308 events and its full duration. The buffer is 64 KB, with
64 to 256 of them.

Everything I said in earlier notes about Windows "reserving" space, and about a
file limit stopping recordings early, was downstream of that one unit error. The
file was not reserved: it was being filled with padding.

## A short recording cannot pass as a success

The recorder now returns how it ended, and every output carries it:

- **INCOMPLETE: recorded 8.0 s of 30 s requested** at the top of the text report
  and of the CSV, a message box and the status line in the window, and a nonzero
  exit code. Proven on the test runner by killing the session with `logman stop`
  at 8 seconds of a 30 second recording.
- **PARTIAL, stopped by hand** when you stop it yourself, with exit code 0,
  because that is not a failure. Proven on the runner through the same code path
  the window uses when it closes.
- **PARTIAL, stopped at the size cap** when the file reaches `--max-mb`, with the
  seconds actually recorded. Proven with `--max-mb 8`, which stopped at 3.3 s.
- A gap before the end is called unexplained. Only a session that had ended is
  reported as ended.

The automatic re-record is gone. It fired on any short recording with a file
limit, so Ctrl+C or closing the window started a second recording over the first.

## One size limit

`--max-mb` is the limit, and Windows enforces it, so it holds even if the program
is killed or hangs. `--file-limit` can only lower it. With the buffers the right
size, the limit no longer bites: 256 MB holds a full minute of idle.

## The smaller things

- The session counters are zeroed before every read, and the trace header is the
  only source of the session's start and end.
- `costtrace clean abc` is refused instead of meaning "delete everything".
- The help text matches the binary, including that `--max-mb` is the limit, that
  `--file-limit` can only lower it, and that reading refuses anything over
  2560 MB. `costtrace show --help` and `--help` on any subcommand now print the
  usage instead of "unknown option".
- The process table's name column is 34 characters, which is what those "digits
  glued to the name" were: layout, not decoding. The CSV proved the names are
  intact. A process with no name now shows `pid:2616` in both the table and the
  CSV instead of an empty field.

## What was executed, and what was only reasoned about

Executed by machine on windows-latest, on the commit this build came from:

- MSVC build, both unit test programs, the window self test, and the window
  started with no arguments and left running.
- Recordings: 12 s idle, 12 s with a 256 MB limit, 12 s with a 480 MB limit, 60 s
  idle, 30 s under CPU load, 30 s at `--max-mb 8`, 30 s stopped from inside, and
  30 s killed from outside with `logman stop`. Full durations, 0 events lost, 0
  buffers lost, accounting 99.9 to 100.0%, files 4 to 10 MB.
- The three stop cases above, each checked for the right status and exit code.

Reasoned about, not executed: closing the window mid-recording with a mouse. It
goes through the same cancel path the runner proved, but nobody has clicked it.
Boot tracing is still unrun. The window's appearance at your DPI is unchecked.

## Still open

- Boot driver initialisation time lands in the System process.
- No sampled stacks, so no per-function cost.
- Services sharing one svchost.exe cannot be separated.
- `costtrace stop` stops whatever kernel trace is running, not only its own. That
  is deliberate and documented.
