import sys

def rep(path, old, new):
    s = open(path).read()
    if s.count(old) != 1:
        print("FAIL", path, repr(old[:70]), s.count(old)); sys.exit(1)
    open(path, 'w').write(s.replace(old, new)); print("ok", path)

# ---- the unit that broke everything: BufferSize is kilobytes ----
rep('src/etw.c',
'''    props->BufferSize = 64 * 1024;
    props->MinimumBuffers = 8;
    props->MaximumBuffers = 64;''',
'''    /* BufferSize is in KILOBYTES, not bytes. It was set to 64 * 1024 here, which
     * asks for 64 MB per buffer; Windows caps a buffer at 16 MB, so every flush
     * wrote a nearly empty 16 MB buffer, the file filled with padding, and the
     * session ended when the file reached its limit. That is the whole story
     * behind the 4.3 s stops, the 320 MB and 3920 MB files, and the events
     * weighing a fraction of the file. 64 means 64 KB. */
    props->BufferSize = 64;
    /* More, smaller buffers, so a burst of events does not exhaust the pool. */
    props->MinimumBuffers = 64;
    props->MaximumBuffers = 256;''')

# ---- one unit in the struct: bytes ----
rep('src/costtrace.h',
'''unsigned ct_file_limit_for(int seconds);''',
'''unsigned ct_file_limit_for(int seconds);
/* EVENT_TRACE_PROPERTIES.BufferSize and the trace header's BufferSize are in
 * kilobytes; everything else in this program works in bytes. */
unsigned ct_buffer_bytes(unsigned kb);''')

s = open('src/core.c').read()
s += '''
unsigned ct_buffer_bytes(unsigned kb)
{
    if (kb > (0xFFFFFFFFu / 1024u)) return 0xFFFFFFFFu;   /* never wrap */
    return kb * 1024u;
}
'''
open('src/core.c', 'w').write(s)
print("ok core.c")

rep('src/etw.c',
'''    st->buffer_size = p->BufferSize;''',
'''    st->buffer_size = ct_buffer_bytes(p->BufferSize);   /* the query answers in KB */''')

rep('src/etw.c',
'''    st->buffer_size = lf.LogfileHeader.BufferSize;''',
'''    st->buffer_size = ct_buffer_bytes(lf.LogfileHeader.BufferSize);   /* KB in the header too */''')

# ---- the printed line, and the comments that claimed Windows hides the size ----
rep('src/etw.c',
'''        /* Windows does not report the buffer size of the kernel logger, so the
         * byte count cannot be derived here. The counters still come through,
         * and the report weighs the events themselves, which is the real number. */
        ct_buf_addf(out, "  buffers written: %llu, events lost: %llu, buffers lost: %llu\\n",''',
'''        /* No usable buffer size, so no byte count can be derived. The counters
         * still come through, and the report weighs the events themselves. */
        ct_buf_addf(out, "  buffers written: %llu, events lost: %llu, buffers lost: %llu\\n",''')

rep('src/core.c',
'''        ct_buf_addf(out, "  data written: %.1f MB in %llu buffers of %u KB (%.2f MB/s), cap %u MB\\n",''',
'''        /* Buffers include whatever padding they carry, so this is the bytes the
         * session flushed, not the bytes the events weigh. The report below is
         * the second number. */
        ct_buf_addf(out, "  buffer bytes: %.1f MB in %llu buffers of %u KB (%.2f MB/s), cap %u MB\\n",''')

rep('src/etw.c',
'''        printf("  data written: not reported by Windows for the kernel logger;\\n"
               "  the report below weighs the events themselves\\n");''', '')
