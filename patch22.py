import sys

def rep(path, old, new):
    s = open(path).read()
    if s.count(old) != 1:
        print("FAIL", path, repr(old[:60]), s.count(old)); sys.exit(1)
    open(path, 'w').write(s.replace(old, new)); print("ok", path)

# The workflow: one clean run without a file limit, and a second with one as a
# comparison that is reported but not required to be good.
p = '.github/workflows/windows.yml'
s = open(p).read()
s = s.replace('''          foreach ($pair in @(@('A', $a), @('B', $b))) {
            $tag = $pair[0]; $log = $pair[1]
            if ($log -match 'warning: no buffer written') {
              Write-Host "::warning::run $tag reported a stall: $(($log -split "`n" | Select-String 'warning: no buffer written') -join ' ')"
            }
            if ($log -match 'the session had already ended on its own') {
              Write-Host "::warning::run $tag: the session ended before the stop was asked for"
            }''',
'''          foreach ($pair in @(@('A', $a), @('B', $b))) {
            $tag = $pair[0]; $log = $pair[1]
            if ($log -match 'warning: no buffer written') {
              Write-Host "::warning::run $tag reported a stall"
            }
            if ($log -match 'the session had already ended on its own') {
              Write-Host "::warning::run $tag: the session ended before the stop was asked for"
            }''')
s = s.replace('''          if ($la[0] -lt 10.0 -and $lb[0] -lt 10.0) {
            $fail += "neither run wrote events for the whole 12 s: $($la[0]) s and $($lb[0]) s"
          } else {
            Write-Host "::notice::one of the two settings keeps writing for the whole recording"
          }''',
'''          if ($la[0] -lt 10.0) {
            $fail += "the recording without a file limit only wrote events for $($la[0]) s of 12"
          }
          if ($lb[0] -lt $la[0] - 1.0) {
            Write-Host "::warning::a file limit shortens the recording: $($lb[0]) s against $($la[0]) s without one"
          }''')
open(p, 'w').write(s)
print("ok workflow")

# The usage text has to say what the two size options now mean.
rep('src/main.c',
'''"Options: --max-mb N caps the trace file (8 to 2048 MB, default 256; the cap can\n"
"not be switched off), --top N sets how many''',
'''"Options: --max-mb N sets the size the recording is allowed (8 to 2048 MB,\n"
"default 256; there is no unlimited setting), --file-limit N asks Windows to size\n"
"the trace file itself (0, the default, leaves the size to Windows: a file limit\n"
"can make a recording stop early on some machines), --top N sets how many''')
