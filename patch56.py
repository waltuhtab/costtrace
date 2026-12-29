import sys

def rep(path, old, new, count=1):
    s = open(path).read()
    if s.count(old) != count:
        print("FAIL", path, repr(old[:60]), s.count(old)); sys.exit(1)
    open(path, 'w').write(s.replace(old, new)); print("ok", path)

rep('src/core.c',
'''    ct_buf_addf(out, "  #  %-26s %6s %12s %8s %8s %10s  %s\\n",''',
'''    ct_buf_addf(out, "  #  %-34s %7s %12s %8s %8s %10s  %s\\n",''')
rep('src/core.c',
'''        ct_buf_addf(out, "%3d  %-26s %6u %12s %8s %8s %10s  %s\\n",''',
'''        ct_buf_addf(out, "%3d  %-34s %7u %12s %8s %8s %10s  %s\\n",''')
# the "(other processes)" row is the only 26s row that takes a literal first
rep('src/core.c',
'''        ct_buf_addf(out, "     %-26s %6s %12s %8s %8s\\n",
                    "(other processes)", "", ms, p1, p2);''',
'''        ct_buf_addf(out, "     %-34s %7s %12s %8s %8s\\n",
                    "(other processes)", "", ms, p1, p2);''')
rep('src/core.c',
'''    ct_buf_addf(out, "     %-26s %6s %12s %8s %8s\\n", "IDLE", "", p1, p2, "");''',
'''    ct_buf_addf(out, "     %-34s %7s %12s %8s %8s\\n", "IDLE", "", p1, p2, "");''')
rep('src/core.c',
'''    ct_buf_addf(out, "     %-26s %6s %12s %8s %8s\\n", "BUSY (all processes)", "", p3, "", "");''',
'''    ct_buf_addf(out, "     %-34s %7s %12s %8s %8s\\n", "BUSY (all processes)", "", p3, "", "");''')
rep('src/core.c',
'''        trunc_name(proc_label(p, lab, sizeof(lab)), nm, sizeof(nm), 26);''',
'''        trunc_name(proc_label(p, lab, sizeof(lab)), nm, sizeof(nm), 34);''')
rep('src/gui.c',
'''    static const int widths[] = {40, 200, 60, 90, 70, 70, 80, 380};''',
'''    static const int widths[] = {40, 280, 70, 90, 70, 70, 80, 380};''')
