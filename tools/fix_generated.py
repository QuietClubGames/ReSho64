"""Post-process N64Recomp's C output for the runtime.

1. Make it valid C++ (the runtime compiles it as C++ so memory access can go through proxy
   objects, see recomp/runtime/hw_mem.h). Jump-table code declares "gpr jr_addend_X = v;"
   mid-function, and C++ forbids a goto jumping past an initialised declaration. Splitting
   it into a declaration plus an assignment is allowed and behaves the same.

2. Add a safe point after every branch label (HW_LABEL_TICK, see runtime/trace.h). Every loop
   goes through a label, so virtual time keeps moving and interrupts get delivered even in
   loops that call no functions (e.g. waiting for vblank). Labels sit on instruction
   boundaries (N64Recomp copies delay-slot instructions into each branch), so taking an
   interrupt there is safe.

3. Turn the jump tables listed in tools/manual_jump_tables.txt into switches (that file says why).

4. Functions listed as "renamed" in the recomp config are emitted as NAME_recomp, and N64Recomp makes
   the game's own calls go straight to that name too. The point of renaming here is to put a wrapper
   of the original name in front (runtime/kernel.cpp), so those calls are pointed back at NAME.

Usage: fix_generated.py <generated dir>
"""
import glob, os, re, sys

decl = re.compile(r'^(\s*)gpr (jr_addend_\w+) = (.*);\s*$', re.M)
label = re.compile(r'^(L_[0-9A-F]{8}):\s*$', re.M)
tail_call = re.compile(r'    LOOKUP_FUNC\(ctx->(r\d+)\)\(rdram, ctx\);\n    TRACE_RETURN\(\)\n    return;\n')

# jr address -> the addresses its table can jump to
manual_tables = {}
tables_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'manual_jump_tables.txt')
if os.path.exists(tables_path):
    for line in open(tables_path):
        f = line.split('#')[0].split()
        if f:
            manual_tables[int(f[0], 16)] = sorted(set(int(x, 16) for x in f[1:]))
tables_done = set()

# functions the runtime wraps: [patches] renamed = [ ... ] in the config next to the generated folder
wrapped = []
for cfg in glob.glob(os.path.join(os.path.dirname(os.path.abspath(sys.argv[1])), '*.toml')):
    if cfg.endswith('.syms.toml'):
        continue
    m = re.search(r'^renamed\s*=\s*\[(.*?)\]', open(cfg).read(), re.M | re.S)
    if m:
        wrapped += re.findall(r'"(\w+)"', m.group(1))
n_wrapped = 0


def apply_manual_tables(src):
    for jr, targets in manual_tables.items():
        at = src.find('    // 0x%08X: jr ' % jr)
        if at < 0:
            continue
        m = tail_call.search(src, at)
        if not m or m.start() - at > 400:
            sys.exit('manual jump table at %08X: the generated code is not the expected tail call' % jr)
        cases = ''.join('        case 0x%08Xu: goto L_%08X;\n' % (t, t) for t in targets)
        switch = ('    switch ((uint32_t)ctx->%s) {\n%s        default: switch_error(__func__, 0x%08X, 0);\n    }\n'
                  % (m.group(1), cases, jr))
        src = src[:m.start()] + switch + src[m.end():]
        for t in targets:
            if re.search(r'^L_%08X:' % t, src, re.M):
                continue
            # the instruction's own line (the last one, if a delay-slot copy comes first)
            hits = [h.start() for h in re.finditer(r'^    // 0x%08X: ' % t, src, re.M)]
            if not hits:
                sys.exit('manual jump table at %08X: target %08X is not in the same function' % (jr, t))
            src = src[:hits[-1]] + 'L_%08X:\n' % t + src[hits[-1]:]
        tables_done.add(jr)
    return src


n_decl = n_label = n_files = 0
for path in glob.glob(os.path.join(sys.argv[1], 'funcs_*.c')):
    src = open(path).read()
    if 'HW_LABEL_TICK' in src:
        continue  # already processed
    n_files += 1
    src = apply_manual_tables(src)
    for name in wrapped:
        src, c = re.subn(r'^(\s+)%s_recomp\(rdram, ctx\);' % name, r'\g<1>%s(rdram, ctx);' % name, src, flags=re.M)
        n_wrapped += c
    src, a = decl.subn(r'\1gpr \2; \2 = \3;', src)
    src, b = label.subn(r'\1:\n    HW_LABEL_TICK()', src)
    n_decl += a
    n_label += b
    open(path, 'w').write(src)
print('split %d jump-table declarations, added %d loop safe points' % (n_decl, n_label))
if n_files:
    missing = sorted(set(manual_tables) - tables_done)
    if missing:
        sys.exit('manual jump tables not found in the generated code: ' + ', '.join('%08X' % x for x in missing))
    if tables_done:
        print('turned %d listed jump table(s) into switches' % len(tables_done))
    if wrapped:
        print('pointed %d call(s) at the runtime wrappers of: %s' % (n_wrapped, ', '.join(wrapped)))
        if not n_wrapped:
            sys.exit('no calls to the wrapped functions were found in the generated code')
