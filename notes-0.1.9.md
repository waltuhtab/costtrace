# CostTrace 0.1.9 - a minute means a minute, and the window is what opens

Two changes in one build: the recording fix that was in 0.1.8, and the window you
asked for. Start it with no arguments and the window opens. Give it any argument
and the command line behaves exactly as before.

    costtrace              the window
    costtrace idle 60      the command line, unchanged

## The recording fix

0.1.7 stopped writing events about four seconds in. The cause was the size limit
this program put on the trace file: given a file limit, Windows stops handing
buffers to the file long before the limit is reached. The same machine recorded
twice on the test runner, with only that setting changed:

    with a 256 MB file limit : events stop at 8.4 s, 16 buffers written, 1 lost
    with no limit            : events run to 12.8 s of a 12.6 s recording,
                               23 buffers written, none lost, accounting 99.7%

So no file limit is asked for any more; Windows sizes the file itself and keeps
writing for the whole recording. `--file-limit N` still exists for anyone who
wants it, and the help text says it can cut a recording short. The recorder also
watches the buffer count while it runs and says so immediately if nothing is
written for five seconds, so a silent short recording cannot happen again.

## The window

Plain Win32 controls, the stock font, no custom drawing. It carries the same
options as the command line rather than a subset:

- Record idle, with seconds and the size cap in the toolbar.
- Open a trace, compare two traces, export CSV.
- Probe a trace: what classes it holds and whether it can be ranked.
- Stop a running session.
- Arm a boot trace, and save and rank the boot trace after the restart.
- About: the name, this version, what the program does, and the MIT licence.

Closing the window while a recording is running asks first, then cancels the
recording through the same stop path Ctrl+C uses, and waits for the recorder to
confirm the session is gone. Closing the window cannot leave a trace session
behind.

## What was executed, and what was only reasoned about

Executed by machine on windows-latest, on the commit this build came from:

- MSVC build, both unit test programs.
- The window: created, all twelve controls checked for, the About text checked
  for its version and licence, then destroyed. Then the real thing started with
  no arguments, left running for four seconds, confirmed still open, and killed.
- The command line with an argument: `help` still answers, and the usage text
  says the window is what opens with no arguments.
- Two real recordings, with and without a file limit: 12.8 s of events for a
  12.6 s recording, 99.7% accounting, class table and process table present.

Reasoned about, not executed: what the window looks like to a person. Nobody has
looked at it. Its layout, its menu behaviour on your machine and the file dialogs
are unverified, and so is closing the window mid-recording, which needs a person
to press the button. Boot tracing is also still unrun.

## Still broken

- Boot driver initialisation time lands in the System process.
- No sampled stacks, so no per-function cost.
- Services sharing one svchost.exe cannot be separated.
- A long process name shows digits glued to the end of it in the table.
