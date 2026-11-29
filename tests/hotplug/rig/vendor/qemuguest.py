"""Host side of the guest readings: QEMU started headless, its QMP socket,
the guest's screen, keys typed into the guest, the serial log the guest
scripts write, and the stick image read back on the host.

Python 3 standard library only. Imported by run_e0.py; see README.md.

Parts of this file follow the method of xHCI98's release matrix
(scripts/vm-matrix/lib/qmp.ps1, legvm.ps1 and leghost.ps1 at xHCI98
3.6.0.0, commit 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5): one short QMP
connection per command, the US Dvorak key map of its NT guests, a screen
taken as settled when two dumps five seconds apart are equal, and the
guest's lines on COM1 read only up to the last complete line. The code
is written for this repository.
"""

import hashlib
import json
import os
import re
import socket
import struct
import subprocess
import time
import zlib


class QmpError(Exception):
    pass


def qmp(port, command, arguments=None, timeout=30.0, allow_error=False):
    """One QMP command on a fresh connection; returns its 'return'."""
    s = socket.create_connection(('127.0.0.1', port), timeout=5.0)
    try:
        s.settimeout(timeout)
        f = s.makefile('rwb')
        f.readline()
        f.write(b'{"execute":"qmp_capabilities"}\r\n')
        f.flush()
        _answer(f, 'qmp_capabilities', False)
        o = {'execute': command}
        if arguments is not None:
            o['arguments'] = arguments
        f.write(json.dumps(o).encode('ascii') + b'\r\n')
        f.flush()
        return _answer(f, command, allow_error)
    finally:
        s.close()


def _answer(f, command, allow_error):
    while True:
        line = f.readline()
        if not line:
            raise QmpError('QMP closed while waiting for ' + command)
        r = json.loads(line.decode('ascii', 'replace'))
        if 'event' in r:
            continue
        if 'error' in r:
            if allow_error:
                return r
            raise QmpError('QMP %s refused: %s' % (command, r['error'].get('desc')))
        return r.get('return')


def hmp(port, line, timeout=30.0):
    return qmp(port, 'human-monitor-command', {'command-line': line}, timeout=timeout)


def cpu_summary(text):
    """One line from HMP's 'info registers' of an x86 guest not in long
    mode: CS, EIP, CR0's PE bit, CPL and HLT, so that a guest which has not
    switched off can be told running protected-mode code, back in real mode
    (PE 0), or halted. A field the text does not hold reads 'unread'."""
    def field(pattern):
        m = re.search(pattern, text or '')
        return m.group(1).upper() if m else 'unread'
    eip = field(r'\bEIP=([0-9A-Fa-f]+)')
    cs = field(r'\bCS\s*=([0-9A-Fa-f]{4})\b')
    cr0 = field(r'\bCR0=([0-9A-Fa-f]+)')
    pe = 'unread' if cr0 == 'unread' else str(int(cr0, 16) & 1)
    return 'CS=%s EIP=%s CR0.PE=%s CPL=%s HLT=%s' % (
        cs, eip, pe, field(r'\bCPL=(\d)'), field(r'\bHLT=(\d)'))


def qmp_up(port):
    try:
        qmp(port, 'query-status', timeout=5.0)
        return True
    except (OSError, QmpError, ValueError):
        return False


def port_free(port):
    s = socket.socket()
    try:
        s.bind(('127.0.0.1', port))
        return True
    except OSError:
        return False
    finally:
        s.close()


# ---------------------------------------------------------------- keys

# A guest whose layout is US Dvorak gets the physical key that types the
# character asked for (the NT images xHCI98's guests were installed with).
QWERTY_ROW = "-=qwertyuiop[]asdfghjkl;'zxcvbnm,./"
DVORAK_ROW = "[]',.pyfgcrl/=aoeuidhtns-;qjkxbmwvz"
QCODE_OF = {' ': 'spc', '-': 'minus', '=': 'equal', '[': 'bracket_left',
            ']': 'bracket_right', '\\': 'backslash', ';': 'semicolon',
            "'": 'apostrophe', ',': 'comma', '.': 'dot', '/': 'slash',
            '`': 'grave_accent'}
SHIFTED_OF = {'!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6',
              '&': '7', '*': '8', '(': '9', ')': '0', '_': '-', '+': '=',
              '{': '[', '}': ']', '|': '\\', ':': ';', '"': "'", '<': ',',
              '>': '.', '?': '/', '~': '`'}


def physical(c, layout):
    if layout != 'dvorak':
        return c
    i = DVORAK_ROW.find(c.lower())
    if i < 0:
        return c
    return QWERTY_ROW[i]


def char_qcodes(c, layout):
    shift = False
    base = c
    if c.isalpha():
        shift = c.isupper()
        base = c.lower()
    elif c in SHIFTED_OF:
        shift = True
        base = SHIFTED_OF[c]
    p = physical(base, layout)
    if p.isalnum():
        name = p
    elif p in QCODE_OF:
        name = QCODE_OF[p]
    else:
        raise ValueError('cannot type %r' % c)
    return (['shift', name] if shift else [name])


def chord_qcodes(chord, layout):
    keys = []
    parts = chord.split('-')
    for i, k in enumerate(parts):
        if i == len(parts) - 1 and len(k) == 1:
            k = physical(k, layout)
            k = QCODE_OF.get(k, k)
        if k == 'win':
            k = 'meta_l'
        keys.append(k)
    return keys


def send_chord(port, chord, layout='qwerty', hold_ms=80):
    """A chord through send-key: QEMU's unbound keyboard (the PS/2 one when
    the USB keyboard is bound to the display, as run_e0.py binds it)."""
    keys = [{'type': 'qcode', 'data': k} for k in chord_qcodes(chord, layout)]
    qmp(port, 'send-key', {'keys': keys, 'hold-time': hold_ms})


def send_text(port, text, layout='qwerty', gap=0.12):
    for c in text:
        codes = char_qcodes(c, layout)
        keys = [{'type': 'qcode', 'data': k} for k in codes]
        qmp(port, 'send-key', {'keys': keys, 'hold-time': 60})
        # A shifted character is given time for its Shift to be released
        # before the next key: 7's Start menu search box, slow under TCG,
        # read "0" after "E" as ")" with the plain gap.
        time.sleep(gap * 4 if 'shift' in codes else gap)


def _events(codes, down):
    return [{'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': k}}}
            for k in codes]


def console_keys(port, console, codes):
    """Press and release a chord on the keyboard bound to a display device's
    console (input-send-event with that display device): the USB keyboard
    run_e0.py binds to the guest's display, and no other."""
    qmp(port, 'input-send-event', {'device': console, 'events': _events(codes, True)})
    time.sleep(0.07)
    qmp(port, 'input-send-event', {'device': console, 'events': _events(list(reversed(codes)), False)})
    time.sleep(0.1)


def console_text(port, console, text, layout='qwerty'):
    for c in text:
        console_keys(port, console, char_qcodes(c, layout))


def console_chord(port, console, chord, layout='qwerty'):
    console_keys(port, console, chord_qcodes(chord, layout))


# ---------------------------------------------------------------- screen

class Screen(object):
    def __init__(self, w, h, rgb):
        self.w, self.h, self.rgb = w, h, rgb

    def px(self, x, y):
        i = (y * self.w + x) * 3
        return self.rgb[i], self.rgb[i + 1], self.rgb[i + 2]

    def digest(self):
        return hashlib.sha256(self.rgb).hexdigest()


def read_ppm(path):
    with open(path, 'rb') as f:
        data = f.read()
    # P6 <w> <h> <max> then one whitespace byte, then the pixels.
    fields = []
    i = 0
    while len(fields) < 4:
        while i < len(data) and data[i:i + 1].isspace():
            i += 1
        j = i
        while j < len(data) and not data[j:j + 1].isspace():
            j += 1
        if j >= len(data):
            raise ValueError('PPM header cut short: ' + path)
        fields.append(data[i:j])
        i = j
    i += 1
    if fields[0] != b'P6':
        raise ValueError('not a binary PPM: ' + path)
    w, h = int(fields[1]), int(fields[2])
    if len(data) < i + w * h * 3:
        raise ValueError('PPM cut short: ' + path)
    return Screen(w, h, data[i:i + w * h * 3])


def write_png(path, scr):
    raw = bytearray()
    row = scr.w * 3
    for y in range(scr.h):
        raw.append(0)
        raw.extend(scr.rgb[y * row:(y + 1) * row])

    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', scr.w, scr.h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b'')
    with open(path, 'wb') as f:
        f.write(png)


def grab(port, path_ppm):
    """The guest's screen now, as a Screen; the PPM is left at path_ppm."""
    qmp(port, 'screendump', {'filename': path_ppm})
    for _ in range(20):
        try:
            return read_ppm(path_ppm)
        except (OSError, ValueError, IndexError):
            time.sleep(0.2)
    return read_ppm(path_ppm)


def shot(port, path_png, scratch):
    """A screendump kept as evidence, as PNG; returns the Screen or None."""
    try:
        s = grab(port, scratch)
        write_png(path_png, s)
        return s
    except Exception:
        return None


def settled(port, scratch, gap=5.0):
    try:
        a = grab(port, scratch).digest()
        time.sleep(gap)
        b = grab(port, scratch).digest()
        return a == b
    except Exception:
        return False


def screen_diff(a, b):
    """Pixels that differ between two screens of the same size, and their
    bounding box (x0, y0, x1, y1); (0, None) when none differ."""
    if a.w != b.w or a.h != b.h:
        return -1, None
    n = 0
    x0 = y0 = 1 << 30
    x1 = y1 = -1
    row = a.w * 3
    for y in range(a.h):
        ra = a.rgb[y * row:(y + 1) * row]
        rb = b.rgb[y * row:(y + 1) * row]
        if ra == rb:
            continue
        for x in range(a.w):
            if ra[x * 3:x * 3 + 3] != rb[x * 3:x * 3 + 3]:
                n += 1
                x0, x1 = min(x0, x), max(x1, x)
                y0, y1 = min(y0, y), max(y1, y)
    if n == 0:
        return 0, None
    return n, (x0, y0, x1, y1)


# ---------------------------------------------------------------- QEMU

def qemu_version(exe):
    out = subprocess.run([exe, '--version'], capture_output=True, text=True).stdout
    return out.splitlines()[0].strip() if out else ''


ACCEL_VAR = 'RDCU_QEMU_ACCEL'
ACCEL_NAMES = ('whpx', 'tcg')

# The profiles whose bases reached their desktops under WHPX in
# docs/testing/whpx-boot-times.md, by the profile key the readings take as
# --guest (run_e0.py, rdcu-nt/run_rdcu.py, and installer/inst_run.py's
# 1064pc and 10pc, the i440FX bases of 10): their runs use WHPX unless
# RDCU_QEMU_ACCEL says otherwise; every other profile stays on TCG.
ACCEL_VETTED = frozenset(('xp', 'vista', '7', '764', '10pc', '1064pc'))


def accel_args(exe, args, env=None, guest=None):
    """args with WHPX tried first where it is to be used.

    RDCU_QEMU_ACCEL=whpx (options may follow: whpx,kernel-irqchip=off)
    asks for it on any run; =tcg forces TCG; unset or empty, a run whose
    guest (the caller's profile key) is in ACCEL_VETTED gets it. Only
    qemu-system-x86_64 has WHPX, and a run with -icount needs TCG, which
    alone counts instructions: those are never changed. The run's own -accel
    options stay after it as the fallback QEMU tries next, TCG when the run
    gave none.

    Returns (args, how): how is 'applied' or 'vetted default (<guest>)'
    when WHPX was put in, else the reason args are unchanged."""
    env = os.environ if env is None else env
    want = (env.get(ACCEL_VAR) or '').strip().lower()
    args = list(args)
    if want and (want.split(',')[0] not in ACCEL_NAMES or
                 want.startswith('tcg,')):
        raise ValueError('%s=%s: only %s is known' % (ACCEL_VAR, want, ', '.join(ACCEL_NAMES)))
    if want == 'tcg':
        return args, 'tcg forced'
    how = 'applied'
    if not want:
        if guest not in ACCEL_VETTED:
            return args, 'not set, %s not vetted' % (guest or 'guest not named')
        want, how = 'whpx', 'vetted default (%s)' % guest
    name = os.path.basename(exe).lower()
    if name.endswith('.exe'):
        name = name[:-4]
    if name != 'qemu-system-x86_64':
        return args, 'not qemu-system-x86_64'
    if '-icount' in args:
        return args, '-icount'
    if '-accel' in args:
        i = args.index('-accel')
        return args[:i] + ['-accel', want] + args[i:], how
    return args + ['-accel', want, '-accel', 'tcg'], how


def accelerator(qmp_port):
    """The accelerator the running QEMU uses ('tcg', 'whpx'), or '' unread."""
    try:
        return (qmp(qmp_port, 'query-accelerators', timeout=5.0) or {}).get('enabled', '')
    except (OSError, QmpError, ValueError):
        return ''


def start_qemu(exe, args, run_dir, tag, qmp_port, guest=None):
    """QEMU with no window of its own; returns the Popen. Waits for QMP.
    The accelerator is chosen by accel_args, guest being the caller's
    profile key (None: no vetted default); once QMP answers, the one QEMU
    names is written to accel-<tag>.txt ('not read' if the query fails)."""
    args, how = accel_args(exe, args, guest=guest)
    with open(os.path.join(run_dir, 'cmdline-%s.txt' % tag), 'w') as f:
        f.write(subprocess.list2cmdline([exe] + args) + '\n')
    err = open(os.path.join(run_dir, 'qemu-%s.err' % tag), 'wb')
    out = open(os.path.join(run_dir, 'qemu-%s.out' % tag), 'wb')
    flags = 0x08000000 if os.name == 'nt' else 0   # CREATE_NO_WINDOW
    p = subprocess.Popen([exe] + args, stdout=out, stderr=err, stdin=subprocess.DEVNULL,
                         creationflags=flags)
    deadline = time.time() + 30
    while not qmp_up(qmp_port):
        if p.poll() is not None:
            raise RuntimeError('QEMU exited at start: ' + _read(os.path.join(run_dir, 'qemu-%s.err' % tag)))
        if time.time() > deadline:
            p.kill()
            raise RuntimeError('QMP did not come up on %d' % qmp_port)
        time.sleep(0.3)
    try:
        with open(os.path.join(run_dir, 'accel-%s.txt' % tag), 'w') as f:
            f.write('%s (%s: %s)\n' % (accelerator(qmp_port) or 'not read', ACCEL_VAR, how))
    except Exception:
        # The caller gets no handle when this raises: QEMU is not left running.
        stop_qemu(p, qmp_port)
        raise
    return p


def stop_qemu(p, qmp_port):
    if p.poll() is not None:
        return
    try:
        qmp(qmp_port, 'quit', timeout=5.0, allow_error=True)
    except Exception:
        pass
    try:
        p.wait(15)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait(10)


def _read(path):
    try:
        with open(path, 'rb') as f:
            return f.read().decode('ascii', 'replace')
    except OSError:
        return ''


def serial_lines(path, prefix='E0 '):
    """The complete lines of the serial log that start with prefix."""
    try:
        with open(path, 'rb') as f:
            text = f.read().decode('ascii', 'replace')
    except OSError:
        return []
    cut = text.rfind('\n')
    if cut < 0:
        return []
    out = []
    for l in text[:cut].split('\n'):
        l = l.rstrip('\r').rstrip()
        if l.startswith(prefix):
            out.append(l)
    return out


def new_overlay(qemu_img, base, fmt, path):
    if os.path.exists(path):
        raise RuntimeError('overlay exists already: ' + path)
    subprocess.run([qemu_img, 'create', '-f', 'qcow2', '-b', os.path.abspath(base), '-F', fmt, path],
                   check=True, capture_output=True)


def image_format(qemu_img, path):
    r = subprocess.run([qemu_img, 'info', '--force-share', '--output=json', path],
                       capture_output=True, text=True, check=True)
    return json.loads(r.stdout)['format']


def make_fat_image(qemu_img, src_dir, path):
    """A FAT16 disk (MBR, one partition) holding src_dir's files, as qcow2,
    made by QEMU's own vvfat driver read once."""
    subprocess.run([qemu_img, 'convert', '-f', 'vvfat', '-O', 'qcow2',
                    'fat:16:' + os.path.abspath(src_dir), path], check=True, capture_output=True)


# ---------------------------------------------------------------- FAT16 read-back

def fat_read_file(qemu_img, image, name, work):
    """The bytes of a file in the root directory of the first FAT12/16
    partition of a disk image (the stick, after the guest wrote it), or
    None when it is not there. The image is converted to raw in work."""
    raw = os.path.join(work, os.path.basename(image) + '.raw')
    subprocess.run([qemu_img, 'convert', '-O', 'raw', image, raw], check=True, capture_output=True)
    try:
        with open(raw, 'rb') as f:
            mbr = f.read(512)
            start = 0
            if mbr[510:512] == b'\x55\xaa' and mbr[0x1c2] in (1, 4, 6, 0x0e):
                start = struct.unpack_from('<I', mbr, 0x1c6)[0] * 512
            f.seek(start)
            bs = f.read(512)
            bps, spc, rsv, nfat, nroot = struct.unpack_from('<HBHBH', bs, 11)
            spf = struct.unpack_from('<H', bs, 22)[0]
            fat_off = start + rsv * bps
            root_off = fat_off + nfat * spf * bps
            data_off = root_off + nroot * 32
            f.seek(fat_off)
            fat = f.read(spf * bps)
            f.seek(root_off)
            root = f.read(nroot * 32)
            want = name.upper()
            for i in range(nroot):
                e = root[i * 32:(i + 1) * 32]
                if e[0] == 0:
                    break
                if e[0] == 0xe5 or e[11] == 0x0f or e[11] & 0x18:
                    continue
                n = e[0:8].decode('ascii', 'replace').rstrip()
                x = e[8:11].decode('ascii', 'replace').rstrip()
                full = n + ('.' + x if x else '')
                if full.upper() != want:
                    continue
                clus = struct.unpack_from('<H', e, 26)[0]
                size = struct.unpack_from('<I', e, 28)[0]
                out = bytearray()
                csize = spc * bps
                while 2 <= clus < 0xfff8 and len(out) < size:
                    f.seek(data_off + (clus - 2) * csize)
                    out.extend(f.read(csize))
                    clus = struct.unpack_from('<H', fat, clus * 2)[0]
                return bytes(out[:size])
            return None
    finally:
        try:
            os.remove(raw)
        except OSError:
            pass


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def _self_test():
    """accel_args's cases; run as: python qemuguest.py --self-test"""
    x64 = 'qemu/qemu-system-x86_64.exe'
    i386 = 'qemu/qemu-system-i386.exe'
    on = {ACCEL_VAR: 'whpx'}
    off = {ACCEL_VAR: 'tcg'}
    tcg = ['-machine', 'pc', '-accel', 'tcg,thread=multi', '-m', '512']
    tcg_w = ['-machine', 'pc', '-accel', 'whpx', '-accel', 'tcg,thread=multi', '-m', '512']
    m256 = ['-m', '256']
    m256_w = ['-m', '256', '-accel', 'whpx', '-accel', 'tcg']
    ic = ['-m', '64', '-icount', 'shift=2']
    cases = [
        # (exe, args, env, guest, args wanted, how wanted)
        (x64, tcg, {}, None, tcg, 'not set, guest not named not vetted'),
        (x64, tcg, {ACCEL_VAR: ' '}, None, tcg, 'not set, guest not named not vetted'),
        (x64, tcg, on, None, tcg_w, 'applied'),
        (x64, tcg, {ACCEL_VAR: 'WHPX'}, None, tcg_w, 'applied'),
        ('qemu-system-x86_64', m256, on, None, m256_w, 'applied'),
        (i386, ['-m', '64'], on, None, ['-m', '64'], 'not qemu-system-x86_64'),
        (x64, ic, on, None, ic, '-icount'),
        (x64, ['-m', '64'], {ACCEL_VAR: 'whpx,kernel-irqchip=off'}, None,
         ['-m', '64', '-accel', 'whpx,kernel-irqchip=off', '-accel', 'tcg'], 'applied'),
        (x64, m256, {ACCEL_VAR: ''}, 'xp', m256_w, 'vetted default (xp)'),
        # Unvetted profiles stay on TCG unless asked.
        (x64, m256, {}, '98se', m256, 'not set, 98se not vetted'),
        (x64, tcg, {}, '2000', tcg, 'not set, 2000 not vetted'),
        (x64, tcg, {}, 'vista64', tcg, 'not set, vista64 not vetted'),
        (x64, tcg, {}, '1064', tcg, 'not set, 1064 not vetted'),
        (x64, m256, on, '98se', m256_w, 'applied'),
        # tcg forced, vetted or not.
        (x64, tcg, off, 'xp', tcg, 'tcg forced'),
        (x64, tcg, {ACCEL_VAR: 'TCG'}, '1064pc', tcg, 'tcg forced'),
        (x64, m256, off, '98se', m256, 'tcg forced'),
        # The exclusions hold for the vetted default too.
        (i386, ['-m', '64'], {}, 'xp', ['-m', '64'], 'not qemu-system-x86_64'),
        (x64, ic, {}, '7', ic, '-icount'),
    ]
    # The vetted default, variable unset, for each vetted profile.
    for g in sorted(ACCEL_VETTED):
        cases.append((x64, tcg, {}, g, tcg_w, 'vetted default (%s)' % g))
    bad = 0
    for exe, args, env, guest, want, how in cases:
        got = accel_args(exe, args, env, guest)
        if got != (want, how):
            bad += 1
            print('FAIL %s %s %s %s: %s' % (exe, args, env, guest, got))
    for v in ('kvm', 'tcgx', 'tcg,garbage'):
        try:
            accel_args(x64, [], {ACCEL_VAR: v}, 'xp')
            bad += 1
            print('FAIL %s accepted' % v)
        except ValueError:
            pass
    print('accel_args: %d cases, %d failed' % (len(cases) + 3, bad))
    # cpu_summary: the lines HMP's 'info registers' prints for a 32-bit
    # guest in protected mode, the same back in real mode, and nothing.
    prot = ('EAX=00000000 EBX=c1a2b3c4 ECX=00000001 EDX=00000000\n'
            'EIP=c0004f2a EFL=00000246 [---Z-P-] CPL=0 II=0 A20=1 SMM=0 HLT=0\n'
            'ES =0030 00000000 ffffffff 00cf9300 DPL=0 DS   [-WA]\n'
            'CS =0028 00000000 ffffffff 00cf9b00 DPL=0 CS32 [-RA]\n'
            'CR0=80000011 CR2=00000000 CR3=00a1c000 CR4=00000000\n')
    real = ('EIP=0000fff0 EFL=00000002 [-------] CPL=0 II=0 A20=1 SMM=0 HLT=1\n'
            'CS =f000 000f0000 0000ffff 00009b00\n'
            'CR0=60000010 CR2=00000000 CR3=00000000 CR4=00000000\n')
    summaries = [
        (prot, 'CS=0028 EIP=C0004F2A CR0.PE=1 CPL=0 HLT=0'),
        (real, 'CS=F000 EIP=0000FFF0 CR0.PE=0 CPL=0 HLT=1'),
        ('', 'CS=unread EIP=unread CR0.PE=unread CPL=unread HLT=unread'),
        (None, 'CS=unread EIP=unread CR0.PE=unread CPL=unread HLT=unread'),
    ]
    sbad = 0
    for text, want in summaries:
        got = cpu_summary(text)
        if got != want:
            sbad += 1
            print('FAIL cpu_summary: %r, wanted %r' % (got, want))
    print('cpu_summary: %d cases, %d failed' % (len(summaries), sbad))
    return 1 if bad or sbad else 0


if __name__ == '__main__':
    import sys
    if sys.argv[1:] == ['--self-test']:
        sys.exit(_self_test())
    sys.exit('usage: python qemuguest.py --self-test')
