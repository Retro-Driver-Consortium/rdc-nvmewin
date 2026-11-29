"""What a guest's screen shows, by a few pixels, and the keys that answer
it: the dialogs an unattended reading meets on Windows 98 SE and ME (the
Add New Hardware wizard, its file copy, the restart question), on 2000
and XP (the unsigned-driver question, the Found New Hardware wizard) and
on Vista and 7 (the unsigned-driver question).

The pixel readings are xHCI98's (scripts/vm-matrix/lib/leghost.ps1 at
xHCI98 3.6.0.0, commit 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5:
Get-Leg98DialogOf, Invoke-LegXpLogoAnswer, Invoke-LegXpFnhPage,
Get-LegNavyCount and the red band of Invoke-LegNt6UnsignedAnswer), carried
over to Python with the same points and colours.
"""

import os
import shutil
import time

import qemuguest as q


def navy(c):
    return c[0] < 40 and c[1] < 40 and c[2] > 120


def dim(c):
    return 120 <= c[0] <= 150 and 120 <= c[1] <= 150 and 125 <= c[2] <= 160


def title_colour(c):
    """The active title colour: navy, or the blue of its gradient."""
    return c[0] < 60 and c[2] > 100 and c[2] > c[1]


def face_colour(c):
    """The grey face of a 98 SE or ME dialog: (192,192,192) in the palette,
    a few steps off in QEMU's screen."""
    return min(c) >= 170 and max(c) <= 225 and max(c) - min(c) <= 24


def titlebar(s):
    """The topmost active title bar on a 98 SE or ME screen: (y, x0, x1),
    the first row holding a run of at least 100 pixels of the active
    title colour (navy, or the blue of its gradient) with a window frame
    above it, or None. A run whose row above is mostly of the title colour
    too (a desktop painted navy or blue, which is of that colour row after
    row) is no title bar: it has no frame above it. The search starts at
    the second row, so a title bar needs one row above it."""
    for y in range(1, s.h - 40):
        x = 0
        while x < s.w:
            if not title_colour(s.px(x, y)):
                x += 1
                continue
            a = x
            while x < s.w and title_colour(s.px(x, y)):
                x += 1
            b = x - 1
            if b - a + 1 >= 100:
                above = sum(1 for xx in range(a, b + 1) if title_colour(s.px(xx, y - 1)))
                if above * 5 < b - a + 1:
                    return y, a, b
    return None


FACE_SHARE_MIN = 0.35


def face_share(s, y0, x0, x1):
    """The share of a 4-pixel grid under a title bar (rows 20 to 140 below
    it) that is a dialog's grey face. The wizard, the file copy and the
    boxes are mostly grey; a console window (black) and Explorer (white)
    are not."""
    n = m = 0
    for y in range(y0 + 20, min(s.h, y0 + 140), 4):
        for x in range(x0, x1 + 1, 4):
            m += 1
            if face_colour(s.px(x, y)):
                n += 1
    return float(n) / m if m else 0.0


def white_field(s, y0, x0, x1):
    """Whether the window under a title bar holds a white edit field (a run
    of 120 white pixels in its next 200 rows): the "Copy files from" box."""
    for y in range(y0 + 20, min(s.h, y0 + 220)):
        run = 0
        for x in range(x0, x1 + 1):
            c = s.px(x, y)
            if c[0] > 245 and c[1] > 245 and c[2] > 245:
                run += 1
                if run >= 120:
                    return True
            else:
                run = 0
    return False


def dialog98(s):
    """What a 98 SE or ME screen shows in front: 'wizard' (an active window
    at least 420 pixels wide: the Add New Hardware wizard), 'copy-files'
    (a smaller one with a white edit field), 'box' (a smaller one without:
    Insert Disk, or a question such as System Settings Change), 'other'
    (no active title bar with a frame above it, or no grey face under it: a
    navy desktop, a console window) or 'unknown'. The fixed points xHCI98 read on
    its q35 screens do not hold on these images, whose windows sit
    elsewhere; the title bar is looked for instead."""
    if s is None:
        return 'unknown'
    t = titlebar(s)
    if t is None:
        return 'other'
    y, x0, x1 = t
    if y > s.h - 60:
        return 'other'
    # A dialog has a grey face under its title bar; a console window
    # (black, or white at its edges) or Explorer is no dialog, and no key
    # is sent to it.
    if face_share(s, y, x0, x1) < FACE_SHARE_MIN:
        return 'other'
    white = white_field(s, y, x0, x1)
    # The wizard's picture panel fills its left part with teal; the file
    # copy's "Copy files from" box, which can be as wide as the wizard,
    # has none there.
    if white and teal_left(s, y, x0, x1) < 1500:
        return 'copy-files'
    if x1 - x0 + 1 >= 420:
        return 'wizard'
    if white:
        return 'copy-files'
    return 'box'


def teal_left(s, y0, x0, x1):
    """Teal points on a 3-pixel grid in the left part of the window under
    a title bar (150 pixels across, 240 down)."""
    n = 0
    for y in range(y0 + 20, min(s.h, y0 + 260), 3):
        for x in range(x0 + 5, min(x1, x0 + 150), 3):
            c = s.px(x, y)
            if c[0] < 100 and c[1] > 100 and c[2] > 100 and abs(c[1] - c[2]) < 20:
                n += 1
    return n


def blue_message(s):
    """A screen of the system's text-mode messages ("Disk Write Error ...
    Press any key to continue"): 80 by 25 characters of 9 by 16 pixels (720
    by 400), at least 60 per cent of an 8-pixel grid the message's blue,
    and a grey band (the message's title or a box)."""
    if s is None or (s.w, s.h) != (720, 400):
        return False
    n = m = grey = 0
    for y in range(4, s.h, 8):
        for x in range(4, s.w, 8):
            c = s.px(x, y)
            m += 1
            if c[0] < 40 and c[1] < 40 and c[2] > 120:
                n += 1
            elif min(c) >= 150 and max(c) <= 200 and max(c) - min(c) <= 10:
                grey += 1       # the text mode's light grey, 168,168,168 in QEMU
    return n * 10 >= m * 6 and grey >= 10


def same_but_cursor(a, b):
    """Whether two text-mode screens differ in at most one character cell
    (9 by 16 pixels), the blinking cursor's. A message on screen shows
    the same at every look but for that cell."""
    if a is None or b is None or (a.w, a.h) != (b.w, b.h):
        return False
    if a.rgb == b.rgb:
        return True
    cells = set()
    row = a.w * 3
    for y in range(a.h):
        ra = a.rgb[y * row:(y + 1) * row]
        rb = b.rgb[y * row:(y + 1) * row]
        if ra == rb:
            continue
        for x in range(a.w):
            if ra[x * 3:x * 3 + 3] != rb[x * 3:x * 3 + 3]:
                cells.add((x // 9, y // 16))
                if len(cells) > 1:
                    return False
    return True


def grid(s, step, pred):
    n = 0
    for y in range(8, s.h, step):
        for x in range(8, s.w, step):
            if pred(s.px(x, y)):
                n += 1
    return n


def xp_logo(s, any_size=False):
    """'logo' for XP's "has not passed Windows Logo testing" box, 'sig2k'
    for 2000's "Digital Signature Not Found", '' for neither. any_size
    also finds XP's box on a screen that is not 1024x768, by its warning
    triangle: a solid yellow block, which a desktop or a window's yellow
    icon does not reach the count of."""
    if s is None:
        return ''
    if s.w == 1024 and s.h == 768:
        if all((lambda c: c[0] > 220 and c[1] > 180 and c[2] < 50)(s.px(x, y))
               for x, y in ((343, 275), (338, 280), (348, 280))):
            return 'logo'
    if any_size:
        # A first count on a 4-pixel grid keeps the usual look cheap; the
        # block count runs only on a screen with yellow on it, and asks for
        # a solid 24x24 block (the triangle), which a yellow icon is not.
        n = 0
        for y in range(2, s.h, 4):
            for x in range(2, s.w, 4):
                c = s.px(x, y)
                if c[0] > 220 and c[1] > 180 and c[2] < 50:
                    n += 1
        if n >= 15:
            for y0 in range(0, s.h - 24 + 1, 8):
                for x0 in range(0, s.w - 24 + 1, 8):
                    m = 0
                    for y in range(y0, y0 + 24):
                        for x in range(x0, x0 + 24):
                            c = s.px(x, y)
                            if c[0] > 220 and c[1] > 180 and c[2] < 50:
                                m += 1
                    if m >= 150:
                        return 'logo'
    teal = grid(s, 8, lambda c: c[0] <= 10 and 120 <= c[1] <= 135 and 120 <= c[2] <= 135)
    if teal >= 100:
        return 'sig2k'
    return ''


def xp_boot(s):
    """True for XP's boot screen: almost all black, with the four-colour
    flag's yellow block on it. A console window's black leaves the rest
    of the screen visible, and a dialog covers much of it, so neither
    passes. XP's last screen ("It is now safe to turn off your computer",
    poweroff_screen) has the flag on black too, and is not the boot
    screen. XP's own screen saver draws the same flag on black, so a
    watcher sends a Shift before it takes this screen for a restart."""
    if s is None:
        return False
    black = yellow = total = 0
    for y in range(2, s.h, 4):
        for x in range(2, s.w, 4):
            total += 1
            c = s.px(x, y)
            if c[0] == 0 and c[1] == 0 and c[2] == 0:
                black += 1
            elif c[0] > 220 and c[1] > 180 and c[2] < 50:
                yellow += 1
    return (total > 0 and black * 20 >= total * 17 and yellow >= 15
            and not poweroff_screen(s))


# XP's "It is now safe to turn off your computer.", as its Standard PC HAL
# draws it under the Windows flag: 213 by 11 pixels of white on black, each
# row a 213-bit number in hex, one bit a pixel, the leftmost pixel its
# highest bit. Read from
# the EHCI rig's own captures of XP's last screen at 640x480 (four
# captures, from two smoke runs, the same pixel for pixel; the message
# at x 215 to 427, y 282 to 292). It is the only shutdown message kept:
# no capture of 2000's last screen, nor of 98 SE's or ME's, was kept, so
# none of those is recognised.
XP_SAFE_W = 213
XP_SAFE_ROWS = (
    '000100000000000030000000000000019800000000000000000000',
    '1d0000000000000040010002000000022000000000000000004000',
    '090000000000000040010002000000022000000000000000004000',
    '0bc11c0f1c49038ef383ce07a25f8077f8447225838e7b8f22f396',
    '09012008a2490401444111022264408a20288a2604514448a24458',
    '09013008a255060f47c111022244408a20288a2404114448a247d0',
    '09010c08a2550191440111022244408a20288a2404114448a24410',
    '09010408a2220091444111022244408a20108a2404514448a24451',
    '1cc138089c22070f4380ce019e444072201071e4038e444f1e3391',
    '000000000000000000000000000000000010000000000008000000',
    '000000000000000000000000000000000020000000000008000000',
)


def _lit_bands(s):
    """The bands of rows holding any pixel that is not black (a channel
    of 40 or more), as (first row, last row) pairs."""
    bands = []
    top = None
    row = s.w * 3
    for y in range(s.h):
        if max(s.rgb[y * row:(y + 1) * row]) >= 40:
            if top is None:
                top = y
        elif top is not None:
            bands.append((top, y - 1))
            top = None
    if top is not None:
        bands.append((top, s.h - 1))
    return bands


def _band_matches(s, y0, rows, width):
    """Whether the band of rows from y0 holds the message: its lit pixels
    span exactly the message's width, each pixel of the message's bits is
    white (every channel 200 or more) and each other one dark (every
    channel below 40)."""
    x0 = None
    for y in range(y0, y0 + len(rows)):
        for x in range(s.w):
            if max(s.px(x, y)) >= 40:
                if x0 is None or x < x0:
                    x0 = x
                break
    if x0 is None or x0 + width > s.w:
        return False
    for i, hexrow in enumerate(rows):
        bits = int(hexrow, 16)
        y = y0 + i
        for x in range(s.w):
            c = s.px(x, y)
            if x0 <= x < x0 + width:
                on = (bits >> (width - 1 - (x - x0))) & 1
            else:
                on = 0
            if on and min(c) < 200:
                return False
            if not on and max(c) >= 40:
                return False
    return True


def poweroff_screen(s):
    """XP's last screen under the Standard PC HAL, "It is now safe to turn
    off your computer.": a band of lit rows exactly as high as the message
    (XP_SAFE_ROWS) whose pixels are the message's, pixel for pixel, white
    on black, wherever on the screen the band sits. Any other screen is
    not it: a blank black screen, a cursor, a desktop, XP's boot screen,
    a halt or stop message, or any other line of text, which has other
    pixels. A shutdown message not kept as a capture (2000's, 98 SE's,
    ME's) is not recognised either, so the host never ends such a guest."""
    if s is None:
        return False
    for top, bottom in _lit_bands(s):
        if bottom - top + 1 == len(XP_SAFE_ROWS) and _band_matches(s, top, XP_SAFE_ROWS, XP_SAFE_W):
            return True
    return False


def fnh_navy(s):
    """Points of a 16-pixel grid that are pure navy: the Found New Hardware
    wizard's left panel on 2000 and XP."""
    if s is None:
        return -1
    return grid(s, 16, lambda c: c[0] == 0 and c[1] == 0 and 128 <= c[2] <= 132)


def nt6_red(s):
    """Points of an 8-pixel grid in the red band of Vista's and 7's
    "Windows can't verify the publisher of this driver software"."""
    if s is None:
        return 0
    return grid(s, 8, lambda c: c[0] >= 170 and c[1] <= 50 and c[2] <= 50)


class Watcher(object):
    """Looks at the screen now and then and answers what it knows.
    mode: '9x', 'xp' (2000 and XP) or 'nt6'. log(line) records each act."""

    def __init__(self, port, layout, mode, shots, log, any_size_logo=False):
        self.port, self.layout, self.mode, self.shots, self.log = port, layout, mode, shots, log
        # XP's unsigned-driver box found at any screen size, not only
        # 1024x768 (the caller's guest runs at another size).
        self.any_size_logo = any_size_logo
        self.scratch = os.path.join(shots, 'watch.ppm')
        self.last = None
        self.same = 0
        self.copy_dirs = []
        self.copy_typed = 0
        self.boot = False
        self.question_key = 'ret'
        self.fnh = True
        self.n = 0
        self.prefix = ''
        self.box_turn = 0
        self.blue_last = None

    def keep(self, s, what):
        self.n += 1
        p = os.path.join(self.shots, '%sw%03d-%s.png' % (self.prefix, self.n, what))
        try:
            q.write_png(p, s)
        except Exception:
            pass
        return os.path.basename(p)

    def look(self):
        try:
            s = q.grab(self.port, self.scratch)
        except Exception:
            return
        if self.mode == '9x':
            self.look9x(s)
        elif self.mode == 'xp':
            if xp_boot(s):
                # XP's own screen saver, after ten minutes with no key, is
                # the same flag on black, moved about the screen: a Shift
                # ends it and leaves a boot screen as it was. Only a flag
                # still there after the Shift is a restart, which the
                # caller reads in self.boot and ends its start.
                q.send_chord(self.port, 'shift')
                time.sleep(3)
                try:
                    s = q.grab(self.port, self.scratch)
                except Exception:
                    return
                if xp_boot(s):
                    self.boot = True
                    return
                self.log('xp screen saver ended by a Shift')
            self.lookxp(s)
        else:
            self.looknt6(s)

    def look9x(self, s):
        if blue_message(s):
            # The system's own text-mode message: the blinking cursor keeps
            # two looks from being identical, so the digest test below
            # never fires. It is answered with Escape at the second look
            # in a row that shows the same message, the cursor's cell
            # masked.
            self.same = 0       # a message between two looks of a dialog
            self.last = None    # breaks their staying the same
            if self.blue_last is not None and same_but_cursor(self.blue_last, s):
                self.blue_last = None
                name = self.keep(s, 'message')
                q.send_chord(self.port, 'esc')
                self.log('9x message: Escape (%s)' % name)
                time.sleep(3)
            else:
                self.blue_last = s
            return
        self.blue_last = None
        d = dialog98(s)
        if d not in ('wizard', 'copy-files', 'box'):
            self.same = 0
            self.last = None
            return
        dig = s.digest()
        if dig == self.last:
            self.same += 1
        else:
            self.same = 0
        self.last = dig
        if self.same < 1:
            return      # act only on a screen that stayed the same
        name = self.keep(s, d)
        if d == 'copy-files':
            # Each folder of copy_dirs is offered once, in turn; a file
            # none of them holds is skipped (Skip File, Alt+S) from then on,
            # and the record says so.
            dirs = self.copy_dirs or [r'C:\WINDOWS\OPTIONS\CABS']
            if self.copy_typed < len(dirs):
                t = dirs[self.copy_typed]
                self.copy_typed += 1
                q.send_chord(self.port, 'home')
                q.send_chord(self.port, 'shift-end')
                q.send_text(self.port, t, self.layout)
                q.send_chord(self.port, 'ret')
                self.log('9x copy-files: typed %s (%s)' % (t, name))
            else:
                q.send_chord(self.port, 'alt-s', self.layout)
                self.log('9x copy-files: Skip File (%s)' % name)
        elif d == 'box':
            # A question takes the phase's answer (Yes before the reading's
            # own phase, No during it); Insert Disk has no such key and
            # takes Enter, so a box still there at the next look gets
            # Enter, and the two alternate.
            self.box_turn += 1
            k = self.question_key if self.box_turn % 2 else 'ret'
            q.send_chord(self.port, k, self.layout)
            self.log('9x box: %s (%s)' % (k, name))
        else:
            q.send_chord(self.port, 'ret')
            self.log('9x %s: Enter (%s)' % (d, name))
        self.same = 0
        self.last = None
        time.sleep(3)

    def lookxp(self, s):
        k = xp_logo(s, self.any_size_logo)
        if k == 'logo':
            name = self.keep(s, 'logo')
            if s.w != 1024 or s.h != 768:
                # A screen not 1024x768 (the EHCI rig's XP base at
                # 640x480): Continue Anyway takes its accelerator, and
                # where the box opens without the focus, Alt+Tab brings it
                # forward and the accelerator is given again. No Enter,
                # which could press STOP Installation.
                q.send_chord(self.port, 'alt-c', self.layout)
                time.sleep(4)
                for _ in range(3):
                    if xp_logo(q.grab(self.port, self.scratch), True) != 'logo':
                        break
                    q.send_chord(self.port, 'alt-tab')
                    time.sleep(2)
                    q.send_chord(self.port, 'alt-c', self.layout)
                    time.sleep(4)
                self.log('xp logo question at %dx%d: Continue Anyway (%s)' % (s.w, s.h, name))
                return
            # The box can open without the focus (its title bar pale):
            # Alt+Tab brings it forward. Then Continue Anyway by its
            # accelerator; where that leaves the box, Shift+Tab moves the
            # focus one control back from STOP Installation and Enter
            # presses the one reached, until the box is gone.
            t = s.px(400, 227)
            if t[0] > 50:
                q.send_chord(self.port, 'alt-tab')
                time.sleep(3)
            q.send_chord(self.port, 'alt-c', self.layout)
            time.sleep(4)
            keys = 'alt-c'
            for _ in range(3):
                if xp_logo(q.grab(self.port, self.scratch)) != 'logo':
                    break
                q.send_chord(self.port, 'shift-tab')
                time.sleep(1)
                q.send_chord(self.port, 'ret')
                keys += ', shift-tab, ret'
                time.sleep(4)
            self.log('xp logo question: Continue Anyway (%s; keys %s)' % (name, keys))
            return
        if k == 'sig2k':
            name = self.keep(s, 'sig2k')
            q.send_chord(self.port, 'ret')
            self.log('2000 box with the teal picture (Digital Signature Not Found, or Unsafe Removal of Device): Enter (%s)' % name)
            time.sleep(3)
            return
        if self.fnh and fnh_navy(s) >= 20:
            dig = s.digest()
            if dig != self.last:
                self.last = dig
                return
            self.last = None
            self.walk_fnh(s)

    def fnh_title(self, s):
        """The Found New Hardware wizard's navy panel: its topmost navy
        point on an 8-pixel grid (x, y), or None. xHCI98's
        Invoke-LegXpFnhPage reads the title bar above it."""
        for y in range(8, s.h, 8):
            for x in range(8, s.w, 8):
                c = s.px(x, y)
                if c[0] == 0 and c[1] == 0 and 128 <= c[2] <= 132:
                    return (x, y)
        return None

    def walk_fnh(self, s):
        """Walks the Found New Hardware wizard (2000, XP) to its end, as
        xHCI98's walk-fnh step does: Alt+T ("No, not this time", XP), then
        Enter on each page, the default button (Next, then Finish).
        Keys go only to the wizard: its title bar, a strip of it read on
        the first page just above the navy panel, must be active (dark
        blue: XP's (0,84,227), the dark end of 2000's gradient; an inactive
        one is pale or grey), and Alt+Tab brings it forward when it is not;
        before each later Enter that strip must still read the same, or the
        wizard is gone or behind another window and nothing is sent."""
        name = self.keep(s, 'fnh')
        pt = self.fnh_title(s)
        if pt is None:
            return
        x0, x1 = max(0, pt[0]), min(s.w, pt[0] + 150)
        y0, y1 = max(0, pt[1] - 22), max(0, pt[1] - 6)

        def strip(scr):
            return [scr.px(x, y) for y in range(y0, y1) for x in range(x0, x1, 2)]

        def active(st):
            reds = sorted(c[0] for c in st if not (c[0] > 200 and c[1] > 200 and c[2] > 200))
            return bool(reds) and reds[len(reds) // 2] < 60

        ref = strip(s)
        if not active(ref):
            q.send_chord(self.port, 'alt-tab')
            time.sleep(3)
            s = q.grab(self.port, self.scratch)
            ref = strip(s)
            if not active(ref):
                self.log('Found New Hardware wizard not brought forward; no key sent (%s)' % name)
                return
        q.send_chord(self.port, 'alt-t', self.layout)
        time.sleep(1)
        q.send_chord(self.port, 'ret')
        pages = 1
        for _ in range(6):
            time.sleep(10)
            s2 = q.grab(self.port, self.scratch)
            if xp_logo(s2):
                self.lookxp(s2)
                continue
            if strip(s2) != ref:
                break
            self.keep(s2, 'fnh-page')
            q.send_chord(self.port, 'ret')
            pages += 1
        self.log('Found New Hardware wizard walked: Alt+T, Enter on %d pages (%s)' % (pages, name))
        time.sleep(3)

    def looknt6(self, s):
        if nt6_red(s) >= 100:
            name = self.keep(s, 'unsigned')
            # "Install this driver software anyway": the box opens without
            # the focus; a click needs none. The pointer, not yet moved at
            # the install, rests at the middle of the screen, on that
            # choice of the centred box (xHCI98's reading).
            q.hmp(self.port, 'mouse_button 1')
            time.sleep(0.3)
            q.hmp(self.port, 'mouse_button 0')
            self.log('nt6 unsigned question: clicked at the pointer (%s)' % name)
            time.sleep(5)

    def escape98(self):
        """98 SE and ME: the Add New Hardware wizard the controller raises
        at every start while it has no driver, escaped when it is on the
        screen (xHCI98's esc-wizard98 step). Returns True when a key was
        sent."""
        try:
            s = q.grab(self.port, self.scratch)
        except Exception:
            return False
        if dialog98(s) not in ('wizard', 'box'):
            return False
        name = self.keep(s, 'esc98')
        q.send_chord(self.port, 'esc')
        self.log('9x wizard escaped (%s)' % name)
        time.sleep(3)
        return True

    def cancel_fnh(self, tries=8):
        """2000 and XP: the Found New Hardware wizard for the controller,
        while it has no driver, cancelled (Escape; Alt+Tab first when the
        wizard does not have the focus). Returns what was done."""
        done = 0
        for _ in range(tries):
            try:
                s = q.grab(self.port, self.scratch)
            except Exception:
                time.sleep(3)
                continue
            if fnh_navy(s) < 20:
                return 'no wizard open (%d cancelled)' % done
            self.keep(s, 'fnh-cancel')
            q.send_chord(self.port, 'esc')
            time.sleep(6)
            s = q.grab(self.port, self.scratch)
            if fnh_navy(s) >= 20:
                q.send_chord(self.port, 'alt-tab')
                time.sleep(3)
                q.send_chord(self.port, 'esc')
                time.sleep(6)
            done += 1
        return 'wizard still open after %d tries' % tries
