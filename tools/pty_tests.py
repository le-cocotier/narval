#!/usr/bin/env python3
"""Headless tests that look at narval's screen: the editor runs in a
pseudo-terminal (tools/pty_harness.py) and pyte emulates the terminal.

    tools/pty_tests.py NARVAL_BINARY REPO_DIR [TEST...]
    tools/pty_tests.py --list

POSIX only. Exits 77 (meson's "skipped") when pyte isn't installed
(python3-pyte, or pip install pyte). A test that needs a program the
machine doesn't have (less, vim) is skipped on its own.
"""
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pty_harness  # noqa: E402
from pty_harness import Narval, Skip, run_tests  # noqa: E402

CTRL_X = '\x18'
DOWN = '\x1b[B'
UP = '\x1b[A'
DEBUG = (CTRL_X, 'B')  # the debugger's prefix: DEBUG + ('b',) toggles a breakpoint

DEBUGGEE = """#include <stdio.h>
static int square(int v) {
  int r = v * v;
  return r;
}
int main(void) {
  int i, total = 0;
  for (i = 0; i < 3; i++)
    total += square(i + 3);
  printf("total %d\\n", total);
  return total % 7;
}
"""


def open_terminal(ed):
    """CTRL-x t, then waits for the shell's prompt."""
    ed.keys(CTRL_X, 't', delay=0.5)
    ed.wait_for('$')


def shell(ed, command):
    ed.write(command + '\r')


def tab_completion_list(binary, repo):
    """Several matches: the panel lists them, and TAB steps through them
    with the one in the prompt highlighted."""
    with Narval(binary, repo) as ed:
        for name in ('alpha1.txt', 'alpha2.txt', 'alpha3.txt', 'beta.txt'):
            with open(ed.path(name), 'w') as f:
                f.write('x\n')
        ed.start('beta.txt')
        ed.keys(CTRL_X, 'f', delay=0.4)
        ed.keys('a', 'l', 'p', '\t', delay=0.3)
        ed.wait_for('3 matches (TAB to cycle)')
        ed.wait_for('alpha1.txt        alpha2.txt        alpha3.txt')
        ed.pump(0.5)  # a pause between TABs must not break the cycle
        ed.keys('\t')
        ed.wait_for('1/3 matches')
        ed.keys('\t')
        ed.wait_for('2/3 matches')
        prompt = [line for line in ed.text() if line.startswith('Open :')]
        assert prompt and prompt[0].endswith('/alpha2.txt'), prompt
        y = next(i for i, line in enumerate(ed.screen.display)
                 if 'alpha1.txt' in line and 'alpha2.txt' in line)
        x1 = ed.screen.display[y].index('alpha1.txt')
        x2 = ed.screen.display[y].index('alpha2.txt')
        row = ed.screen.buffer[y]
        assert (row[x2].bg, row[x2].bold) != (row[x1].bg, row[x1].bold), \
            'the selected match is not highlighted'
        # Typing makes the list stale: it goes away.
        ed.keys('x', delay=0.3)
        assert not any('matches' in line for line in ed.text()), ed.text()
        ed.keys('\x1b', delay=0.3)
        ed.quit()


def terminal_alternate_screen(binary, repo):
    """less draws on the alternate screen and pages with scrolling; on
    quitting, the shell's screen comes back as it was."""
    if not shutil.which('less'):
        raise Skip('no less')
    with Narval(binary, repo) as ed:
        with open(ed.path('long.txt'), 'w') as f:
            f.write(''.join('line %d\n' % i for i in range(1, 201)))
        ed.start()
        open_terminal(ed)
        shell(ed, 'echo before-less')
        ed.wait_for('before-less', 5)
        shell(ed, 'LESS= less long.txt')
        ed.wait_for('line 20')
        assert not any('before-less' in line for line in ed.text()), \
            'the alternate screen is not blank'
        ed.keys(' ', delay=0.5)      # a page down
        ed.wait_for('line 40')
        ed.keys('k', delay=0.5)      # one line up: scrolls the screen down
        top = ed.text()[0]
        ed.keys('j', delay=0.5)      # and down again
        assert ed.text()[0] != top, 'less did not scroll'
        ed.keys('q', delay=0.5)
        ed.wait_for('before-less')
        assert not any('line 40' in line for line in ed.text()), \
            "less's screen is still there:\n" + '\n'.join(ed.text())
        ed.quit()


def terminal_unbound_chord(binary, repo):
    """In a terminal pane, a chord's unbound second key (CTRL-x h CTRL-x)
    ends the chord: the shell has the keys again, and CTRL-x CTRL-c quits
    without leaving the terminal's keys first."""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        ed.keys(CTRL_X, 'h', CTRL_X, delay=0.3)
        shell(ed, 'echo chord-$((40+2))')
        ed.wait_for('chord-42', 5)
        ed.keys(CTRL_X, '\x03', delay=0.3)
        status = ed.wait_exit(5)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status


def terminal_quit_ignored_hangup(binary, repo):
    """A shell that ignores SIGHUP doesn't keep the editor from quitting."""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        shell(ed, "trap '' HUP")
        ed.pump(0.5)
        ed.keys(CTRL_X, '\x03', delay=0.3)
        status = ed.wait_exit(5)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status


def terminal_vim(binary, repo):
    """vim (scroll regions, insert/delete line, the alternate screen):
    what it shows matches the file, and editing it works."""
    vim = shutil.which('vim') or shutil.which('vim.tiny')
    if not vim:
        raise Skip('no vim')
    with Narval(binary, repo) as ed:
        with open(ed.path('v.txt'), 'w') as f:
            f.write(''.join('row %02d\n' % i for i in range(1, 61)))
        ed.start()
        open_terminal(ed)
        shell(ed, '%s -u NONE -N -i NONE v.txt' % vim)
        ed.wait_for('row 01')
        ed.keys('G', delay=0.5)     # to the end: the screen scrolls
        ed.wait_for('row 60')
        ed.keys('\x15', delay=0.5)  # CTRL-u: half a page up, scrolling down
        rows = [line for line in ed.text() if line.startswith('row ')]
        numbers = [int(line[4:6]) for line in rows]
        assert len(rows) > 20 and numbers == list(range(numbers[0], numbers[0] + len(rows))), \
            'the screen is not the file:\n' + '\n'.join(ed.text())
        ed.keys('g', 'g', delay=0.3)
        ed.wait_for('row 01')
        ed.keys('d', 'd', delay=0.3)  # delete line: the rest moves up
        lines = ed.text()
        first = next(i for i, line in enumerate(lines) if 'row 02' in line)
        assert 'row 03' in lines[first + 1], lines
        # Insert a line above. CTRL-c leaves insert mode: ESC is the
        # terminal pane's own key (back to the editor, config/init.lisp).
        ed.keys('O', 'n', 'e', 'w', '\x03', delay=0.2)
        ed.wait_for('new')
        ed.keys(':', 'w', 'q', '\r', delay=0.5)
        ed.wait_for('$ ')
        with open(ed.path('v.txt')) as f:
            text = f.read().splitlines()
        assert text[:2] == ['new', 'row 02'], text[:3]
        ed.quit()


def terminal_colors(binary, repo):
    """256-colour and truecolour SGR reach the screen."""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        shell(ed, r"printf '\033[38;5;208mORANGE\033[0m \033[48;2;10;20;30mDEEP\033[0m\n'")
        ed.wait_for('ORANGE DEEP')
        y = next(i for i, line in enumerate(ed.screen.display)
                 if 'ORANGE DEEP' in line and 'printf' not in line)
        x = ed.screen.display[y].index('ORANGE')
        assert ed.screen.buffer[y][x].fg == 'ff8700', ed.screen.buffer[y][x]
        x = ed.screen.display[y].index('DEEP')
        assert ed.screen.buffer[y][x].bg == '0a141e', ed.screen.buffer[y][x]
        ed.quit()


def terminal_wrap(binary, repo):
    """Output wider than the pane wraps onto the next line instead of
    being cut at the pane's edge, and a line that exactly fills it leaves
    no blank line after it."""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        # The marker is computed by the shell: the echo of the typed command
        # (which shows long before its output, on a slow machine) spells
        # "end$((1+1))", not "end2".
        shell(ed, "printf 'W%.0s' $(seq 1 130); echo; "
                  "printf 'F%.0s' $(seq 1 100); echo; echo end$((1+1))")
        ed.wait_for('end2')
        lines = ed.text()
        y = next((i for i, line in enumerate(lines) if line.startswith('WWW')), None)
        assert y is not None, 'the screen:\n' + '\n'.join(lines)
        assert lines[y] == 'W' * 100 and lines[y + 1] == 'W' * 30, lines[y:y + 2]
        assert lines[y + 2] == 'F' * 100 and lines[y + 3] == 'end2', lines[y + 2:y + 4]
        ed.quit()


def terminal_wide_characters(binary, repo):
    """The shell moving the cursor on a line with wide characters lands
    where the terminal shows it."""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        # Two wide characters, back to the line's start, then 5 columns on.
        shell(ed, "printf '\\344\\270\\255\\346\\226\\207abc\\r\\033[5CX\\n'")
        ed.wait_for('中文aXc')
        ed.quit()


def terminal_fast_typing(binary, repo):
    """A line typed into the terminal pane in one burst arrives whole (the
    keystroke loss in TODO.md doesn't reproduce here)."""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        shell(ed, 'cat > typed.txt')
        ed.pump(0.5)
        line = ''.join(chr(ord('a') + i % 26) for i in range(100))
        ed.write(line + '\r')
        ed.pump(0.5)
        for ch in line[:40]:        # and one key at a time, 2 ms apart
            ed.write(ch)
            ed.pump(0.002)
        ed.write('\r\x04')
        # cat has written everything once the file is complete; poll for it
        # rather than waiting a fixed time, which a slow machine (a
        # sanitizer build on a busy CI runner) outlasts.
        want = line + '\n' + line[:40] + '\n'
        got = ''
        for _ in range(int(100 * pty_harness.TIME_SCALE)):
            ed.pump(0.1)
            with open(ed.path('typed.txt')) as f:
                got = f.read()
            if got == want:
                break
        assert got == want, '%r; the screen:\n%s' % (got, '\n'.join(ed.text()))
        ed.quit()


def terminal_long_burst(binary, repo):
    """A 2000-character command line sent in one write reaches the shell
    whole: more than macOS's ~1 KB pty input queue between the harness and
    the editor. (Not into `cat`: a canonical-mode line longer than 1024
    bytes is discarded by the macOS tty itself, editor or not.)"""
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        line = ''.join(chr(ord('a') + i % 26) for i in range(2000))
        shell(ed, 'echo ' + line + ' > long.txt')
        got = ''
        # Slower under a sanitizer, or a busy machine: each character goes
        # through the pane and its echo is drawn.
        for _ in range(int(100 * pty_harness.TIME_SCALE)):
            ed.pump(0.1)
            if os.path.exists(ed.path('long.txt')):
                with open(ed.path('long.txt')) as f:
                    got = f.read()
                if got.endswith('\n'):
                    break
        assert got == line + '\n', '%d bytes: %r; the screen:\n%s' % (
            len(got), got[:80], '\n'.join(ed.text()))
        ed.quit()


def breakpoint_gutter(binary, repo):
    """CTRL-x B b puts a breakpoint in the gutter; it moves down with a
    line inserted above it, and CTRL-x B b again takes it away."""
    with Narval(binary, repo) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(DEBUGGEE)
        ed.start('t.c')
        ed.wait_for('square')
        ed.keys(DOWN, DOWN, *DEBUG, 'b')
        ed.wait_for('Added breakpoint at line 3')
        assert re.match(r'\s*3 ●', ed.text()[2]), ed.text()[2]
        ed.keys('\x1b[A', '\x1b[A', '\r', delay=0.2)  # a line above it
        ed.pump(0.3)
        assert re.match(r'\s*4 ●', ed.text()[3]), ed.text()[:5]
        ed.keys(DOWN, DOWN, *DEBUG, 'b')
        ed.wait_for('Removed breakpoint at line 4')
        assert '●' not in ''.join(ed.text())
        ed.keys(CTRL_X, 'u', delay=0.3)  # undo the new line, quit unsaved
        ed.quit()


def pane_cursors(binary, repo):
    """Two panes on the same file each keep their own cursor: moving in one
    doesn't move the other, and lines inserted above a pane's cursor carry
    it down with its line."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        with open(ed.path('p.txt'), 'w') as f:
            f.write(''.join('line %d\n' % i for i in range(1, 41)))
        ed.start('p.txt')
        ed.wait_for('line 20')
        ed.keys(CTRL_X, '"', delay=0.4)      # split: the new pane has focus
        ed.keys(*([DOWN] * 5))               # its cursor to line 6
        ed.keys(CTRL_X, 'o', delay=0.3)      # the first pane: still on line 1
        ed.keys('A', '\r', delay=0.2)       # a line inserted above line 6
        ed.keys(CTRL_X, 'o', delay=0.3)
        ed.keys('B', delay=0.3)
        lines = ed.text()
        assert lines[0].split('│')[0].rstrip().endswith('A'), lines[:3]
        assert any('Bline 6' in line for line in lines), lines[:10]
        assert not any('Bline' in line and 'Bline 6' not in line for line in lines), lines[:10]
        for _ in range(3):
            ed.keys(CTRL_X, 'u', delay=0.2)
        ed.quit()


MOUSE_MODE = 1000 << 5  # pyte keeps private modes shifted left by 5


def wheel(row, col, up=False):
    """An SGR wheel notch at 1-based screen cell (row, col)."""
    return '\x1b[<%d;%d;%dM' % (64 if up else 65, col, row)


def click(row, col):
    """An SGR left press and release at 1-based screen cell (row, col)."""
    return ('\x1b[<0;%d;%dM' % (col, row), '\x1b[<0;%d;%dm' % (col, row))


def mouse_wheel_and_click(binary, repo):
    """The editor asks for mouse reports; a wheel notch scrolls the view 3
    lines with the cursor kept on screen; a click past a line's end puts
    the cursor at its end, one on the gutter at its start; nothing of a
    report is ever typed. Quitting turns the reports off again."""
    with Narval(binary, repo) as ed:
        with open(ed.path('m.txt'), 'w') as f:
            f.write(''.join('line %d\n' % i for i in range(1, 101)))
        ed.start('m.txt')
        ed.wait_for('line 20')
        assert MOUSE_MODE in ed.screen.mode, sorted(ed.screen.mode)
        ed.keys(wheel(5, 20), wheel(5, 20), delay=0.3)
        lines = ed.text()
        assert lines[0].split()[-1] == '7', lines[:3]
        assert ed.screen.cursor.y == 0, ed.screen.cursor.y  # rode along on line 7
        ed.keys(wheel(5, 20, up=True), delay=0.3)
        assert ed.text()[0].split()[-1] == '4', ed.text()[:3]
        ed.keys(*click(10, 90), 'X', delay=0.3)  # row 10 shows line 13
        assert ed.text()[9].endswith('line 13X'), ed.text()[9]
        ed.keys(*click(12, 1), 'Y', delay=0.3)
        assert 'Yline 15' in ed.text()[11], ed.text()[11]
        assert not any('65;' in line or '<0' in line for line in ed.text()), ed.text()
        ed.keys(CTRL_X, 'u', delay=0.2)
        ed.keys(CTRL_X, 'u', delay=0.2)
        ed.quit()
        ed.pump(0.2)
        assert MOUSE_MODE not in ed.screen.mode, sorted(ed.screen.mode)


def mouse_split_panes(binary, repo):
    """A click in the other pane gives it focus and its cursor goes where
    clicked; the wheel scrolls the pane under the pointer only."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        with open(ed.path('p.txt'), 'w') as f:
            f.write(''.join('line %d\n' % i for i in range(1, 101)))
        ed.start('p.txt')
        ed.wait_for('line 20')
        ed.keys(CTRL_X, '"', delay=0.4)        # side by side, right one focused
        ed.keys(*click(5, 30), 'L', delay=0.3)  # left pane, line 5
        assert ed.text()[4].split('│')[0].rstrip().endswith('line 5L'), ed.text()[4]
        assert ed.screen.cursor.x < 50, ed.screen.cursor.x
        ed.keys(wheel(5, 80), delay=0.3)       # the right pane scrolls
        left, right = ed.text()[0].split('│')
        assert left.split()[-1] == '1' and right.split()[-1] == '4', ed.text()[0]
        ed.keys(CTRL_X, 'u', delay=0.2)
        ed.quit()


def close_panes(binary, repo):
    """CTRL-x 0 closes the pane you're in: the pane it was split from
    grows back over it and takes focus, the buffer stays open. CTRL-x 1
    keeps only the pane you're in, with its own scroll."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        with open(ed.path('p.txt'), 'w') as f:
            f.write(''.join('line %d\n' % i for i in range(1, 101)))
        ed.start('p.txt')
        ed.wait_for('line 20')
        ed.keys(CTRL_X, '"', delay=0.4)      # left | right, right focused
        ed.keys(CTRL_X, '%', delay=0.4)      # right split top/bottom
        assert '[3 panes]' in ed.text()[-2], ed.text()[-2]
        assert any('├' in line for line in ed.text()), ed.text()
        ed.keys(CTRL_X, '0', delay=0.4)      # the bottom-right one goes
        lines = ed.text()
        assert '[2 panes]' in lines[-2], lines[-2]
        assert not any('├' in line for line in lines), lines
        assert all('│' in line for line in lines[:-2]), lines  # full height
        ed.keys('Q', delay=0.3)              # focus is in the top-right one
        assert ed.screen.cursor.x > 50, ed.screen.cursor.x
        ed.keys(CTRL_X, '0', delay=0.4)
        lines = ed.text()
        assert not any('│' in line for line in lines[:-2]), lines
        assert lines[0].endswith('Qline 1'), lines[0]  # p.txt still open
        ed.keys(CTRL_X, '0', delay=0.4)
        ed.wait_for('Only one pane')
        ed.keys(CTRL_X, '"', delay=0.4)      # right focused again
        ed.keys(*([DOWN] * 60), delay=0.4)   # scrolled down to line 61
        ed.keys(CTRL_X, 'o', delay=0.3)      # left: still at the top
        ed.keys(CTRL_X, 'o', delay=0.3)      # back to the right one
        ed.keys(CTRL_X, '1', delay=0.4)
        lines = ed.text()
        assert not any('│' in line for line in lines[:-2]), lines
        assert 'panes]' not in lines[-2], lines[-2]
        assert any(line.endswith(' line 61') for line in lines), lines
        assert not any(line.endswith('Qline 1') for line in lines), lines
        ed.keys(CTRL_X, 'u', delay=0.2)
        ed.quit()


def daemon_mouse(binary, repo):
    """A daemon window gets mouse reports too: the request goes out with
    what the daemon draws, and the client turns it off when it closes."""
    name = daemon_name('mouse')
    with Narval(binary, repo) as ed:
        try:
            with open(ed.path('m.txt'), 'w') as f:
                f.write(''.join('line %d\n' % i for i in range(1, 101)))
            ed.start('-c', '--name=' + name, 'm.txt')
            ed.wait_for('line 20')
            assert MOUSE_MODE in ed.screen.mode, sorted(ed.screen.mode)
            ed.keys(wheel(5, 20), delay=0.4)
            assert ed.text()[0].split()[-1] == '4', ed.text()[:3]
            ed.quit()
            ed.pump(0.2)
            assert MOUSE_MODE not in ed.screen.mode, sorted(ed.screen.mode)
        finally:
            ed.run('--kill', '--force', '--name=' + name)


def gdb_with_dap():
    """gdb 14 or later (it speaks the Debug Adapter Protocol), or None."""
    gdb = shutil.which('gdb')
    if not gdb or not shutil.which('cc'):
        return None
    out = subprocess.run([gdb, '--version'], capture_output=True, text=True).stdout
    m = re.search(r'(\d+)\.\d+', out.splitlines()[0] if out else '')
    return gdb if m and int(m.group(1)) >= 14 else None


def debug_session(binary, repo, config):
    """A debug session with the adapter `config` (Lisp for personal-config)
    sets up: stop at a breakpoint, see the stack and the variables, step,
    evaluate, run to the end. The files are reached through HOME, which on
    macOS is under /var, a link to /private/var."""
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(DEBUGGEE)
        subprocess.run(['cc', '-g', '-O0', '-o', ed.path('t'), ed.path('t.c')],
                       check=True)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n' + config + '\n')
        ed.start('t.c')
        ed.wait_for('square')
        ed.keys(DOWN, DOWN, *DEBUG, 'b')
        ed.keys(*DEBUG, 'c')
        ed.wait_for('Debug program:')
        ed.write(ed.path('t') + '\r')
        ed.wait_for('Arguments:')
        ed.write('\r')
        ed.wait_for('stopped (breakpoint)', 20)
        ed.wait_for('v = 3  (int)')
        assert re.match(r'\s*3 ▶', ed.text()[2]), ed.text()[2]
        assert any('#1 main  t.c:9' in line for line in ed.text()), ed.text()
        ed.keys(*DEBUG, 'n')
        ed.wait_for('r = 9  (int)')
        assert re.match(r'\s*4 ▶', ed.text()[3]), ed.text()[3]
        ed.keys(*DEBUG, 'e', delay=0.3)
        ed.write('v * 10\r')
        ed.wait_for('v * 10 = 30')
        # The cursor followed the program to line 4: back up to the
        # breakpoint and take it away, so the program runs to its end.
        ed.keys('\x1b[A', *DEBUG, 'b')
        ed.keys(*DEBUG, 'c')
        ed.wait_for('the program exited with code 1')
        assert any('total 50' in line for line in ed.text()), ed.text()
        # The breakpoint was found at once, not left pending until the
        # program loaded (gdb gets the program on its command line).
        ed.keys(*DEBUG, 'o', delay=0.5)
        ed.wait_for('total 50')
        assert not any('No source file' in line for line in ed.text()), ed.text()
        ed.quit()


def debugger_gdb(binary, repo):
    """The session against gdb -i dap."""
    if sys.platform == 'darwin':
        raise Skip('gdb on macOS needs code signing to run programs')
    if not gdb_with_dap():
        raise Skip('needs gdb 14 or later and cc')
    debug_session(binary, repo, '(dap-adapter "c" "gdb" "-q" "-i" "dap")')


# prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY): with Yama's ptrace_scope 1 (the
# default on Ubuntu, and on a CI container without CAP_SYS_PTRACE) gdb may only
# attach to its own descendants; the program here is the test's, not gdb's, so
# it allows any process to attach, as a program would for its debugger. gdb's
# DAP "attach" request is answered with success whatever ptrace says, so
# without this the session just stays "starting" with a pending breakpoint.
ATTACHEE = """#include <stdio.h>
#include <unistd.h>
#include <sys/prctl.h>
static volatile int ticks;
static void tick(void) {
  ticks++;
}
int main(void) {
  prctl(PR_SET_PTRACER, (unsigned long)-1);
  printf("ready\\n");
  fflush(stdout);
  for (;;) {
    tick();
    usleep(50000);
  }
}
"""


def debugger_attach(binary, repo):
    """CTRL-x B a lists the running processes; picking one attaches gdb to
    it, its breakpoints work, and stopping detaches, the program going on."""
    if sys.platform == 'darwin':
        raise Skip('gdb on macOS needs code signing to run programs')
    if not gdb_with_dap():
        raise Skip('needs gdb 14 or later and cc')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(ATTACHEE)
        subprocess.run(['cc', '-g', '-O0', '-o', ed.path('t'), ed.path('t.c')],
                       check=True)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(dap-adapter "c" "gdb" "-q" "-i" "dap")\n')
        program = subprocess.Popen([ed.path('t')], stdout=subprocess.PIPE)
        try:
            assert program.stdout.readline() == b'ready\n'
            ed.start('t.c')
            ed.wait_for('ticks++')
            ed.keys(*([DOWN] * 5), *DEBUG, 'b')
            ed.wait_for('Added breakpoint at line 6')
            ed.keys(*DEBUG, 'a', delay=0.5)
            ed.wait_for('Attach to')
            ed.keys(*str(program.pid), delay=0.05)
            ed.wait_for(ed.path('t'))
            ed.keys('\r', delay=0.3)
            ed.wait_for('stopped (breakpoint)', 30)
            assert re.match(r'\s*6 ▶', ed.text()[5]), ed.text()[5]
            ed.keys(*DEBUG, 'q', delay=0.5)
            ed.wait_for('Detached from the program', 20)
            ed.pump(0.5)
            assert program.poll() is None, 'the program ended with the session'
            ed.quit()
        finally:
            program.kill()
            program.wait()


def debugger_lldb(binary, repo):
    """The session against lldb-dap, as packages/c sets it up on macOS."""
    if sys.platform != 'darwin' or not shutil.which('cc'):
        raise Skip('macOS only')
    if subprocess.run(['xcrun', '-f', 'lldb-dap'], capture_output=True).returncode != 0:
        raise Skip('no lldb-dap (Xcode command line tools)')
    debug_session(binary, repo, '(define LSP #f)\n(add-package "c")')


def debugger_python_in_terminal(binary, repo):
    """debugpy with "console": "integratedTerminal": its runInTerminal
    request runs the program in a *debuggee* pane, where it reads what is
    typed, while breakpoints and the panel work as usual."""
    if subprocess.run([sys.executable, '-c', 'import debugpy'],
                      capture_output=True).returncode != 0:
        raise Skip('no debugpy (pip install debugpy)')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('t.py'), 'w') as f:
            f.write("name = input('name? ')\n"
                    "total = len(name)\n"
                    "print('hello', name, total)\n")
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(dap-adapter "py" "%s" "-m" "debugpy.adapter")\n'
                    '(define (debug-in-terminal) (debug-start \'(("program" . "%s")'
                    ' ("console" . "integratedTerminal"))))\n'
                    % (sys.executable, ed.path('t.py')))
        ed.start('t.py')
        ed.wait_for('hello')
        ed.keys(DOWN, *DEBUG, 'b')
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'debug-in-terminal', delay=0.02)
        ed.keys('\r', delay=0.3)
        ed.wait_for('*debuggee*', 30)
        for _ in range(100):  # the program's prompt, not the code's line
            if any(line.startswith('name?') for line in ed.text()):
                break
            ed.pump(0.1)
        ed.write('bob\r')                # the program's pane has the keys
        ed.wait_for('stopped (breakpoint)', 20)
        ed.keys('\x1b', delay=0.3)       # out of the terminal's keys
        ed.keys(*DEBUG, 'c')
        ed.wait_for('hello bob 3', 20)
        ed.wait_for('exited with code 0', 20)
        ed.quit()


def debugger_logpoints(binary, repo):
    """A logpoint writes to the output without stopping; a breakpoint with
    a hit count lets the first hits go by."""
    if subprocess.run([sys.executable, '-c', 'import debugpy'],
                      capture_output=True).returncode != 0:
        raise Skip('no debugpy (pip install debugpy)')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('t.py'), 'w') as f:
            f.write("total = 0\n"
                    "for i in range(5):\n"
                    "    total += i\n"
                    "    total += 0\n"
                    "print('total', total)\n")
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(dap-adapter "py" "%s" "-m" "debugpy.adapter")\n'
                    '(define (debug-t) (debug-start \'(("program" . "%s"))))\n'
                    % (sys.executable, ed.path('t.py')))
        ed.start('t.py')
        ed.wait_for('total')
        ed.keys(DOWN, DOWN, *DEBUG, 'L', delay=0.3)
        ed.wait_for('Log (')
        ed.write('i is {i}\r')
        ed.wait_for('Line 3 logs: i is {i}')
        assert re.match(r'\s*3 ◉', ed.text()[2]), ed.text()[2]
        ed.keys(DOWN, *DEBUG, 'h', delay=0.3)
        ed.wait_for('Stop after how many hits')
        ed.write('3\r')
        ed.wait_for('Breakpoint at line 4 stops on hit 3')
        assert re.match(r'\s*4 ◆', ed.text()[3]), ed.text()[3]
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'debug-t', delay=0.02)
        ed.keys('\r', delay=0.3)
        ed.wait_for('stopped (breakpoint)', 30)
        ed.wait_for('i = 2')
        ed.wait_for('i is 2')
        assert not any('i is 3' in line for line in ed.text())
        ed.keys(*DEBUG, 'b')  # line 4: off again, so it runs to the end
        ed.keys(*DEBUG, 'c')
        ed.wait_for('exited with code 0', 20)
        ed.keys(*DEBUG, 'o', delay=0.5)
        ed.wait_for('i is 4')
        ed.wait_for('total 10')
        ed.quit()


def debugger_exceptions(binary, repo):
    """Exception breakpoints: with debugpy's "raised" filter on, an
    exception the program catches still stops it; the prompt lists the
    adapter's filters once a session runs."""
    if subprocess.run([sys.executable, '-c', 'import debugpy'],
                      capture_output=True).returncode != 0:
        raise Skip('no debugpy (pip install debugpy)')
    with Narval(binary, repo, rows=30, cols=140) as ed:
        with open(ed.path('t.py'), 'w') as f:
            f.write("try:\n"
                    "    raise ValueError('boom')\n"
                    "except ValueError:\n"
                    "    pass\n"
                    "print('done')\n")
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(dap-adapter "py" "%s" "-m" "debugpy.adapter")\n'
                    '(define (debug-t) (debug-start \'(("program" . "%s"))))\n'
                    % (sys.executable, ed.path('t.py')))
        ed.start('t.py')
        ed.wait_for('boom')
        ed.keys(*DEBUG, 'E', delay=0.3)
        ed.wait_for('Stop on exceptions')
        ed.write('raised\r')
        ed.wait_for('Exceptions that stop the program: raised')
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'debug-t', delay=0.02)
        ed.keys('\r', delay=0.3)
        ed.wait_for('stopped (', 30)
        for _ in range(50):  # the call stack comes after the stop
            if re.match(r'\s*2 ▶', ed.text()[1]):
                break
            ed.pump(0.1)
        assert re.match(r'\s*2 ▶', ed.text()[1]), ed.text()[1]
        ed.keys(*DEBUG, 'E', delay=0.3)
        ed.wait_for('*raised (')
        ed.wait_for('uncaught (')
        ed.keys('\x1b', delay=0.3)
        ed.keys(*DEBUG, 'c')
        ed.wait_for('exited with code 0', 20)
        ed.quit()


def debugger_watches(binary, repo):
    """Watch expressions: shown in the panel with their value at each stop,
    added before the session or while it's paused, and taken away. The
    lines up to the stopped one show their variables' values."""
    if subprocess.run([sys.executable, '-c', 'import debugpy'],
                      capture_output=True).returncode != 0:
        raise Skip('no debugpy (pip install debugpy)')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('t.py'), 'w') as f:
            f.write("total = 0\n"
                    "for i in range(3):\n"
                    "    total += i\n"
                    "print('total', total)\n")
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(dap-adapter "py" "%s" "-m" "debugpy.adapter")\n'
                    '(define (debug-t) (debug-start \'(("program" . "%s"))))\n'
                    % (sys.executable, ed.path('t.py')))
        ed.start('t.py')
        ed.wait_for('total')
        ed.keys(*DEBUG, 'w', delay=0.3)
        ed.write('total * 10\r')
        ed.wait_for('Watching total * 10')
        ed.keys(DOWN, DOWN, *DEBUG, 'b')
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'debug-t', delay=0.02)
        ed.keys('\r', delay=0.3)
        ed.wait_for('stopped (breakpoint)', 30)
        ed.wait_for('total * 10 = 0')
        ed.keys(*DEBUG, 'w', delay=0.3)
        ed.write('i + 100\r')
        ed.wait_for('i + 100 = 100')
        ed.keys(*DEBUG, 'c')
        ed.wait_for('i + 100 = 101', 20)
        ed.keys(*DEBUG, 'c')
        ed.wait_for('i + 100 = 102', 20)
        ed.wait_for('total * 10 = 10')
        # The values after the lines that use them (DEBUG-INLINE-VALUES).
        ed.wait_for('total = 1, i = 2')
        assert 'total = 1, i = 2' in ed.text()[2], ed.text()[2]
        assert 'i = 2' in ed.text()[1], ed.text()[1]
        assert '=' not in ed.text()[3], ed.text()[3]
        ed.keys(*DEBUG, 'W', delay=0.3)   # offers the last one added
        ed.wait_for('Stop watching: i + 100')
        ed.write('\r')
        ed.wait_for('Stopped watching i + 100')
        assert not any('i + 100' in line for line in ed.text()[:-1])
        assert any('total * 10 = 10' in line for line in ed.text())
        ed.keys(*DEBUG, 'b')  # off again, so it runs to the end
        ed.keys(*DEBUG, 'c')
        ed.wait_for('exited with code 0', 20)
        ed.quit()


def python_session(ed, adapter_lisp):
    """A breakpoint, a stop, a variable, then the end, with debugpy reached
    as `adapter_lisp` (the arguments of dap-adapter after "py")."""
    with open(ed.path('t.py'), 'w') as f:
        f.write("total = 0\n"
                "for i in range(3):\n"
                "    total += i\n"
                "print('total', total)\n")
    with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
        f.write('\n(dap-adapter "py" %s)\n'
                '(define (debug-t) (debug-start \'(("program" . "%s"))))\n'
                % (adapter_lisp, ed.path('t.py')))
    ed.start('t.py')
    ed.wait_for('total')
    ed.keys(DOWN, DOWN, *DEBUG, 'b')
    ed.keys('\x1bx', delay=0.4)
    ed.keys(*'debug-t', delay=0.02)
    ed.keys('\r', delay=0.3)
    ed.wait_for('stopped (breakpoint)', 30)
    ed.wait_for('total = 0')
    ed.keys(*DEBUG, 'b')  # off again, so it runs to the end
    ed.keys(*DEBUG, 'c')
    ed.wait_for('exited with code 0', 20)
    ed.keys(*DEBUG, 'o', delay=0.5)
    ed.wait_for('total 3')
    ed.quit()


def debugger_over_tcp(binary, repo):
    """An adapter that listens on a port: started by narval with {port}
    in its arguments, or already running and named as tcp:HOST:PORT."""
    if subprocess.run([sys.executable, '-c', 'import debugpy'],
                      capture_output=True).returncode != 0:
        raise Skip('no debugpy (pip install debugpy)')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        python_session(ed, '"%s" "-m" "debugpy.adapter" "--host" "127.0.0.1" "--port" "{port}"'
                       % sys.executable)
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            port = probe.getsockname()[1]
        adapter = subprocess.Popen([sys.executable, '-m', 'debugpy.adapter', '--host',
                                    '127.0.0.1', '--port', str(port)],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            python_session(ed, '"tcp:127.0.0.1:%d"' % port)
        finally:
            adapter.kill()
            adapter.wait()


def terminal_app_shift_function_keys(binary, repo):
    """Terminal.app sends Shift+F5-F12 as the VT220's F13-F20 codes
    (ESC [25~ ... ESC [34~); xterm and iTerm2 send ESC [15;2~."""
    with Narval(binary, repo) as ed:
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(map-key "SHIFT-F5" \'(editor-insert-char "A") "no-prefix")'
                    '\n(map-key "SHIFT-F11" \'(editor-insert-char "B") "no-prefix")'
                    '\n(map-key "SHIFT-F12" \'(editor-insert-char "C") "no-prefix")\n')
        with open(ed.path('k.txt'), 'w') as f:
            f.write('\n')
        ed.start('k.txt')
        ed.keys('\x1b[25~', '\x1b[33~', '\x1b[34~', '\x1b[15;2~', delay=0.3)
        ed.wait_for('ABCA')
        ed.keys(CTRL_X, 'u', CTRL_X, 'u', CTRL_X, 'u', CTRL_X, 'u', delay=0.2)
        ed.quit()


def modified_keys(binary, repo):
    """Alt/Option and Ctrl combinations bind under any of their names
    (OPTION-q is ALT-q); an unbound Alt+letter still types the letter; the
    editor asks for modifyOtherKeys and turns it off on the way out."""
    with Narval(binary, repo) as ed:
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(map-key "OPTION-q" \'(editor-insert-char "A") "no-prefix")'
                    '\n(map-key "CTRL-1" \'(editor-insert-char "B") "no-prefix")'
                    '\n(map-key "CTRL-ARROW-UP" \'(editor-insert-char "C") "no-prefix")'
                    '\n(map-key "C-M-k" \'(editor-insert-char "D") "no-prefix")'
                    '\n(map-key "SHIFT-TAB" \'(editor-insert-char "E") "no-prefix")'
                    '\n(map-key "ALT-SHIFT-p" \'(editor-insert-char "F") "no-prefix")'
                    '\n(map-key "CTRL-SHIFT-a" \'(editor-insert-char "G") "no-prefix")'
                    '\n(map-key "ALT-F5" \'(editor-insert-char "H") "no-prefix")\n')
        with open(ed.path('k.txt'), 'w') as f:
            f.write('\n')
        ed.start('k.txt')
        ed.wait_for('k.txt')
        assert b'\x1b[>4;1m' in ed.output, ed.output[-200:]
        ed.keys('\x1bq', '\x1b[27;5;49~', '\x1b[1;5A', '\x1b\x0b', '\x1b[Z', '\x1bP',
                '\x1b[97;6u', '\x1b\x1b[15~', '\x1bz', '\x1b[1;5C', 'y', delay=0.3)
        # Unbound: Alt+z types "z", Ctrl+Right moves right like Right.
        ed.wait_for('ABCDEFGHzy')
        for _ in range(10):
            ed.keys(CTRL_X, 'u', delay=0.1)
        ed.quit()
        ed.pump(0.2)
        assert ed.output.rfind(b'\x1b[>4;0m') > ed.output.rfind(b'\x1b[>4;1m')


def terminal_modified_keys(binary, repo):
    """A terminal pane's program gets modified keys as xterm sends them."""
    if not shutil.which('od'):
        raise Skip('no od')
    with Narval(binary, repo) as ed:
        ed.start()
        open_terminal(ed)
        shell(ed, "stty raw -echo; head -c 20 | od -An -c; stty sane")
        ed.pump(0.5)
        # Alt+j, Ctrl+Left, Ctrl+1, Ctrl+Alt+a: 20 bytes, od's 16 a line.
        ed.keys('\x1bj', '\x1b[1;5D', '\x1b[27;5;49~', '\x1b\x01', delay=0.2)
        ed.wait_for('033   j 033   [   1   ;   5   D 033   [   2   7   ;   5   ;   4')
        ed.wait_for("9   ~ 033 001")
        ed.quit()


def daemon_name(tag):
    return 'test-%s-%d' % (tag, os.getpid())


def daemon_in_background(binary, repo):
    """narval --daemon returns at once, the daemon going on in the
    background; a second one is refused; -c opens a window on it."""
    name = daemon_name('bg')
    with Narval(binary, repo) as ed:
        try:
            rc, out = ed.run('--daemon=' + name)
            assert rc == 0 and 'started' in out, (rc, out)
            rc, out = ed.run('--daemon=' + name)
            assert rc == 1 and 'already running' in out, (rc, out)
            with open(ed.path('a.txt'), 'w') as f:
                f.write('alpha\n')
            ed.start('-c', '--name=' + name, 'a.txt')
            ed.wait_for('alpha')
            ed.quit()
        finally:
            rc, out = ed.run('--kill', '--force', '--name=' + name)
        assert rc == 0, out


def daemon_started_by_client(binary, repo):
    """narval -c with no daemon running starts one."""
    name = daemon_name('auto')
    with Narval(binary, repo) as ed:
        try:
            ed.start('-c', '--name=' + name)
            ed.wait_for('closes this window')
            ed.quit()
            rc, out = ed.run('--kill', '--name=' + name)
            assert rc == 0, out
        finally:
            ed.run('--kill', '--force', '--name=' + name)


def daemon_window_directory(binary, repo):
    """Each daemon window works from the directory its narval -c ran in:
    the open-file prompt starts there, and so does a terminal pane."""
    name = daemon_name('cwd')
    with Narval(binary, repo) as ed:
        try:
            os.makedirs(ed.path('proj/sub'))
            rc, out = ed.run('--daemon=' + name)
            assert rc == 0, out
            ed.start('-c', '--name=' + name, cwd='proj/sub')
            ed.wait_for('closes this window')
            ed.keys(CTRL_X, 'f', delay=0.4)
            ed.wait_for('proj/sub/')
            ed.keys('\x1b', delay=0.3)  # no file after all
            open_terminal(ed)
            shell(ed, 'pwd')
            ed.wait_for(ed.path('proj/sub'))
            ed.quit()
        finally:
            ed.run('--kill', '--force', '--name=' + name)


def daemon_prompt_other_windows(binary, repo):
    """While one window has a prompt open, another goes on: it takes keys
    and redraws, but can't kill or edit the buffer the prompt's command
    holds. A second prompt opened in it closes first; then the first
    window's keys are read again."""
    name = daemon_name('prompt')
    with Narval(binary, repo) as a:
        try:
            with open(a.path('a.txt'), 'w') as f:
                f.write('alpha\n')
            with open(a.path('b.txt'), 'w') as f:
                f.write('beta\n')
            rc, out = a.run('--daemon=' + name)
            assert rc == 0, out
            a.start('-c', '--name=' + name, 'a.txt')
            a.wait_for('alpha')
            with Narval(binary, repo, home=a.home) as b:
                b.start('-c', '--name=' + name, 'b.txt')
                b.wait_for('beta')
                a.keys(CTRL_X, 'f', delay=0.5)       # A: the open-file prompt
                a.wait_for('Open :')
                b.keys(*'xyz', delay=0.1)            # B goes on
                b.wait_for('xyzbeta')
                a.pump(0.3)
                # A's buffer is held by its prompt: B can't kill or edit it.
                for _ in range(3):                   # to a.txt
                    if any('alpha' in line for line in b.text()[:2]):
                        break
                    b.keys(CTRL_X, '\x1b[C', delay=0.4)
                b.wait_for('alpha')
                b.keys(CTRL_X, 'k', delay=0.4)
                b.wait_for('Another window has a prompt open on this buffer')
                b.keys('Q', delay=0.3)
                assert not any('Qalpha' in line for line in b.text()), b.text()[:3]
                for _ in range(3):                   # back to b.txt
                    if any('xyzbeta' in line for line in b.text()):
                        break
                    b.keys(CTRL_X, '\x1b[C', delay=0.4)
                b.wait_for('xyzbeta')
                a.pump(0.3)
                b.keys('\x1bx', delay=0.4)          # B: a prompt of its own
                b.wait_for('M-x:')
                a.keys('\x1b', delay=0.5)           # read once B's is closed
                assert not any('Aborted' in line for line in a.text()), a.text()[-2:]
                b.keys('\x1b', delay=0.4)
                b.wait_for('Aborted')
                a.wait_for('Aborted', 5)
                for _ in range(3):
                    b.keys(CTRL_X, 'u', delay=0.2)
                b.quit()
            a.quit()
        finally:
            a.run('--kill', '--force', '--name=' + name)

def daemon_stop_signals(binary, repo):
    """Ctrl-C on a daemon with an unsaved buffer warns; a second one stops
    it, keeping the changes in autosave and taking the socket away. A
    closed terminal (SIGHUP) stops one at once."""
    name = daemon_name('sig')
    with Narval(binary, repo) as daemon:
        try:
            with open(daemon.path('u.txt'), 'w') as f:
                f.write('text\n')
            daemon.start('--daemon=' + name, '--foreground')
            daemon.wait_for('daemon "%s" running' % name)
            with Narval(binary, repo, home=daemon.home) as window:
                window.start('-c', '--name=' + name, 'u.txt')
                window.wait_for('text')
                window.keys('X', delay=0.3)  # unsaved now
                window.quit()                # the window only
            os.kill(daemon.pid, signal.SIGINT)
            daemon.wait_for('press Ctrl-C again')
            assert daemon.status is None and os.waitpid(daemon.pid, os.WNOHANG)[0] == 0, \
                'one Ctrl-C stopped it'
            os.kill(daemon.pid, signal.SIGINT)
            status = daemon.wait_exit(10)
            assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status
            daemon.wait_for('~/.narval/autosave')
            saved = os.listdir(daemon.path('.narval/autosave'))
            assert any(entry.endswith('u.txt') for entry in saved), saved
            rc, out = daemon.run('--kill', '--name=' + name)
            assert rc == 1, 'still reachable: ' + out
        finally:
            daemon.run('--kill', '--force', '--name=' + name)
    with Narval(binary, repo) as daemon:
        try:
            daemon.start('--daemon=' + name, '--foreground')
            daemon.wait_for('running')
            os.kill(daemon.pid, signal.SIGHUP)
            status = daemon.wait_exit(10)
            assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status
        finally:
            daemon.run('--kill', '--force', '--name=' + name)


def daemon_debug_per_project(binary, repo):
    """In a daemon, each project has its own debug session: one paused in
    project a doesn't stop project b from debugging, and a window opened on
    a later finds a's session where it was left."""
    if subprocess.run([sys.executable, '-c', 'import debugpy'],
                      capture_output=True).returncode != 0:
        raise Skip('no debugpy (pip install debugpy)')
    name = daemon_name('dbg')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        for proj in ('a', 'b'):
            os.makedirs(ed.path(proj + '/.git'))
            with open(ed.path(proj + '/t.py'), 'w') as f:
                f.write("total = 0\n"
                        "for i in range(3):\n"
                        "    total += i\n"
                        "print('%s total', total)\n" % proj)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(dap-adapter "py" "%s" "-m" "debugpy.adapter")\n' % sys.executable)
            for proj in ('a', 'b'):
                f.write('(define (debug-%s) (debug-start \'(("program" . "%s"))))\n'
                        % (proj, ed.path(proj + '/t.py')))
        try:
            rc, out = ed.run('--daemon=' + name)
            assert rc == 0, out
            for proj in ('a', 'b'):
                ed.start('-c', '--name=' + name, 't.py', cwd=proj)
                ed.wait_for('%s total' % proj)
                ed.keys(DOWN, DOWN, *DEBUG, 'b')
                ed.keys('\x1bx', delay=0.4)
                ed.keys(*('debug-' + proj), delay=0.02)
                ed.keys('\r', delay=0.3)
                ed.wait_for('stopped (breakpoint)', 30)
                ed.quit()
            ed.start('-c', '--name=' + name, 't.py', cwd='a')
            ed.wait_for('a total')
            ed.keys(DOWN, DOWN, *DEBUG, 'b')  # off again, so it runs to the end
            ed.keys(*DEBUG, 'c')
            ed.wait_for('exited with code 0', 20)
            ed.keys(*DEBUG, 'o', delay=0.5)
            ed.wait_for('a total 3')
            assert not any('b total 3' in line for line in ed.text())
            ed.quit()
        finally:
            ed.run('--kill', '--force', '--name=' + name)


def project_root_start(binary, repo):
    """With a project open, the open-file prompt, dired's prompt and a new
    terminal start at the project root, not where narval was started.
    Wide, so a long $TMPDIR (macOS) fits on the prompt line."""
    with Narval(binary, repo, cols=250) as ed:
        os.makedirs(ed.path('proj/.git'))
        os.makedirs(ed.path('proj/sub'))
        os.makedirs(ed.path('elsewhere'))
        with open(ed.path('proj/sub/a.txt'), 'w') as f:
            f.write('x\n')
        ed.start('../proj/sub/a.txt', cwd='elsewhere')
        ed.keys(CTRL_X, 'f', delay=0.4)
        ed.wait_for('Open :')
        prompt = [line for line in ed.text() if line.startswith('Open :')]
        assert prompt and prompt[0].endswith('/proj/'), prompt
        ed.keys('\x1b', delay=0.3)
        ed.keys(CTRL_X, 'd', delay=0.4)
        ed.wait_for('Dired (directory):')
        prompt = [line for line in ed.text() if line.startswith('Dired')]
        assert prompt and prompt[0].rstrip('/').endswith('/proj'), prompt
        ed.keys('\x1b', delay=0.3)
        open_terminal(ed)
        shell(ed, 'pwd')
        ed.wait_for('/proj', 5)
        assert not any('elsewhere' in line for line in ed.text()), ed.text()
        ed.quit()


STM32_IOC = """#MicroXplorer Configuration settings - do not modify
Mcu.Family=STM32F4
Mcu.Name=STM32F407V(E-G)Tx
Mcu.UserName=STM32F407VGTx
ProjectManager.TargetToolchain=Makefile
"""

STM32_MAKEFILE = """build/fw.elf: main.c
\tmkdir -p build
\tcc -g -O0 -o build/fw.elf main.c
"""

# Stands in for openocd: says what it was asked to do.
FAKE_OPENOCD = """#!/bin/sh
printf '%s\\n' "$@" > "$HOME/proj/openocd.args"
echo "fake openocd: programmed"
"""


def stm32_project(ed):
    """An STM32CubeMX-style Makefile project, built for the host so gdb
    can debug it, and a fake openocd on PATH."""
    os.makedirs(ed.path('proj/.git'))
    os.makedirs(ed.path('bin'))
    with open(ed.path('proj/main.c'), 'w') as f:
        f.write(DEBUGGEE)
    with open(ed.path('proj/blinky.ioc'), 'w') as f:
        f.write(STM32_IOC)
    with open(ed.path('proj/Makefile'), 'w') as f:
        f.write(STM32_MAKEFILE)
    with open(ed.path('bin/openocd'), 'w') as f:
        f.write(FAKE_OPENOCD)
    os.chmod(ed.path('bin/openocd'), 0o755)
    ed.extra_env = {'PATH': ed.path('bin') + ':' + os.environ.get('PATH', '')}


STM32 = (CTRL_X, 'E')


def stm32_build_and_flash(binary, repo):
    """CTRL-x E i finds the MCU in the .ioc; CTRL-x E f builds in *stm32*,
    then flashes the .elf the build made, with openocd's target for it."""
    if not shutil.which('make') or not shutil.which('cc'):
        raise Skip('needs make and cc')
    with Narval(binary, repo, rows=30, cols=140) as ed:
        stm32_project(ed)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "stm32")\n')
        ed.start('proj/main.c')
        ed.wait_for('square')
        ed.keys(*STM32, 'i', delay=0.5)
        ed.wait_for('STM32F407VGTx (STM32F4)')
        ed.wait_for('target/stm32f4x.cfg with interface/stlink.cfg')
        ed.wait_for('Build system  make')
        ed.keys(CTRL_X, 'k', delay=0.3)
        ed.keys(*STM32, 'f', delay=0.3)
        ed.wait_for('Flash: done', 30)
        with open(ed.path('proj/openocd.args')) as f:
            args = f.read().split('\n')
        assert args[:4] == ['-f', 'interface/stlink.cfg', '-f', 'target/stm32f4x.cfg'], args
        # narval passes the real path (/tmp is a link to /private/tmp on macOS).
        elf = os.path.realpath(ed.path('proj/build/fw.elf'))
        assert args[5] == 'program {' + elf + '} verify reset exit', args
        assert any('fake openocd: programmed' in line for line in ed.text()), ed.text()
        ed.quit()


def stm32_build_failure_stops(binary, repo):
    """A build that fails stops there: nothing is flashed."""
    if not shutil.which('make'):
        raise Skip('needs make')
    with Narval(binary, repo, rows=30, cols=140) as ed:
        stm32_project(ed)
        with open(ed.path('proj/Makefile'), 'w') as f:
            f.write('all:\n\t@echo broken build; exit 2\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "stm32")\n')
        ed.start('proj/main.c')
        ed.wait_for('square')
        ed.keys(*STM32, 'f', delay=0.3)
        ed.wait_for('Build failed (exit code 2): see *stm32*', 30)
        ed.pump(0.5)
        assert not os.path.exists(ed.path('proj/openocd.args'))
        ed.quit()


def stm32_project_settings(binary, repo):
    """A setting in the project's .narval/init.lisp wins over the package's
    default once the project is trusted (CTRL-x p t)."""
    with Narval(binary, repo, rows=30, cols=140) as ed:
        stm32_project(ed)
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/.narval/init.lisp'), 'w') as f:
            f.write('(define stm32-openocd-target "target/custom.cfg")\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "stm32")\n')
        ed.start('proj/main.c')
        ed.wait_for('square')
        ed.keys(*STM32, 'i', delay=0.5)
        ed.wait_for('target/stm32f4x.cfg')
        ed.keys(CTRL_X, 'k', delay=0.3)
        ed.keys(CTRL_X, 'p', 't', delay=0.5)
        ed.wait_for('trusted')
        ed.keys(*STM32, 'i', delay=0.5)
        ed.wait_for('target/custom.cfg with interface/stlink.cfg')
        ed.quit()


def stm32_debug(binary, repo):
    """CTRL-x E d builds, flashes, then attaches gdb (DAP) to the gdb
    server through `target remote`: here gdbserver on a pipe, the way
    openocd runs. The breakpoint set before is hit."""
    if sys.platform == 'darwin':
        raise Skip('gdb on macOS needs code signing to run programs')
    if not gdb_with_dap() or not shutil.which('gdbserver') or not shutil.which('make'):
        raise Skip('needs gdb 14 or later, gdbserver, make and cc')
    with Narval(binary, repo, rows=30, cols=140) as ed:
        stm32_project(ed)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "stm32")\n'
                    '(define stm32-gdb "gdb")\n'
                    '(define stm32-gdb-server "remote")\n'
                    '(define stm32-gdb-remote "| gdbserver - build/fw.elf")\n')
        ed.start('proj/main.c')
        ed.wait_for('square')
        ed.keys(DOWN, DOWN, *DEBUG, 'b')
        ed.keys(*STM32, 'd', delay=0.3)
        ed.wait_for('stopped (breakpoint)', 40)
        ed.wait_for('v = 3  (int)')
        assert os.path.exists(ed.path('proj/openocd.args'))
        ed.keys(*DEBUG, 'q', delay=0.5)
        ed.pump(1)
        ed.quit()


FAKE_SERVER_INSTALL = """printf 'Password: '
read answer
mkdir -p "$HOME/bin"
printf '#!/bin/sh\\ncat >/dev/null\\n' > "$HOME/bin/narval-fake-ls"
chmod +x "$HOME/bin/narval-fake-ls"
echo "installed with $answer"
"""


def lsp_install(binary, repo):
    """A file whose language server isn't on PATH: narval offers the
    registered install command, runs it in *lsp-install* (where it can be
    answered), and once the server is there asks to start it."""
    with Narval(binary, repo, rows=30, cols=140) as ed:
        ed.extra_env = {'PATH': ed.path('bin') + ':' + os.environ.get('PATH', '')}
        with open(ed.path('install.sh'), 'w') as f:
            f.write(FAKE_SERVER_INSTALL)
        with open(ed.path('a.zz'), 'w') as f:
            f.write('hello\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(lsp-server "zz" "zz" "narval-fake-ls")\n'
                    '(lsp-server-install "narval-fake-ls" "any" "narval-no-such-tool x"'
                    ' "any" "sh install.sh")\n')
        ed.start('a.zz')
        ed.wait_for("narval-fake-ls isn't installed. Install it with `sh install.sh`? (y/n)")
        ed.write('y\r')
        ed.wait_for('Password:')
        ed.wait_for('$ sh install.sh')
        ed.write('hunter2\r')
        ed.wait_for('installed with hunter2')
        ed.wait_for('Start the narval-fake-ls language server for this project? (y/n)')
        ed.write('n\r')
        ed.pump(0.3)
        assert any('hello' in line for line in ed.text()), ed.text()
        ed.quit()


def lsp_install_declined(binary, repo):
    """Saying no to the install: nothing runs, and it isn't asked again
    for the next file of that server. With no command that can run, the
    message names what installing it needs."""
    with Narval(binary, repo, rows=30, cols=140) as ed:
        for name in ('a.zz', 'b.zz', 'c.yy'):
            with open(ed.path(name), 'w') as f:
                f.write('x\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(lsp-server "zz" "zz" "narval-fake-ls")\n'
                    '(lsp-server-install "narval-fake-ls" "any" "sh -c true")\n'
                    '(lsp-server "yy" "yy" "narval-other-ls")\n'
                    '(lsp-server-install "narval-other-ls" "any" "narval-no-such-tool i")\n')
        ed.start('a.zz')
        ed.wait_for("Install it with `sh -c true`? (y/n)")
        ed.write('n\r')
        ed.wait_for('Not installing narval-fake-ls')
        ed.keys(CTRL_X, 'f', delay=0.4)
        ed.wait_for('Open :')
        ed.write('b.zz\r')
        ed.pump(0.8)
        assert not any('Install it with' in line for line in ed.text()), ed.text()
        assert not any('*lsp-install*' in line for line in ed.text()), ed.text()
        ed.keys(CTRL_X, 'f', delay=0.4)
        ed.wait_for('Open :')
        ed.write('c.yy\r')
        ed.wait_for("narval-other-ls isn't installed, and installing it needs narval-no-such-tool")
        ed.quit()


def debug_log_buffer(binary, repo):
    """CTRL-x h l opens *debug-log*: what was logged since the start (the
    config loading, the packages), and l shows less detail."""
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('d.txt'), 'w') as f:
            f.write('text\n')
        ed.start('d.txt')
        ed.wait_for('text')
        ed.keys(CTRL_X, 'h', 'l', delay=0.5)
        ed.wait_for('ready in')
        ed.keys('a', delay=0.3)              # the top: the start of the log
        screen = '\n'.join(ed.text())
        assert 'starting on d.txt' in screen, screen
        assert 'config loaded in' in screen, screen
        assert '[package] ' in screen, screen
        ed.keys('l', 'l', delay=0.5)         # debug -> info -> warn
        screen = '\n'.join(ed.text())
        assert 'config loaded in' not in screen, screen
        ed.keys('l', 'l', 'l', 'a', delay=0.5)    # error -> debug, everything again
        ed.wait_for('config loaded in')
        ed.keys('q', delay=0.3)
        ed.quit()


def config_reload(binary, repo):
    """CTRL-x c r reloads the config: a setting personal-config now sets
    applies, one it no longer sets is back to its default, and a mistake
    is reported without losing the keys."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        personal = ed.path('.narval/packages/personal-config/init.lisp')
        with open(personal) as f:
            original = f.read()
        with open(ed.path('d.txt'), 'w') as f:
            f.write('reload me\n')
        ed.start('d.txt')
        ed.wait_for('reload me')
        assert any(re.match(r'\s*1\s+reload me', line) for line in ed.text()), ed.text()

        with open(personal, 'w') as f:
            f.write(original + '\n(define LINE-NUMBERS #f)\n')
        ed.keys(CTRL_X, 'c', 'r', delay=0.5)
        ed.wait_for('Config reloaded')
        # No gutter: the text starts at the left margin.
        assert any(re.match(r'\s{0,2}reload me', line) for line in ed.text()), ed.text()
        assert 'Config reloaded (' in ed.text()[-1] and 'ms)' in ed.text()[-1], ed.text()

        with open(personal, 'w') as f:
            f.write(original + '\n(this-is-not-defined)\n')
        ed.keys(CTRL_X, 'c', 'r', delay=0.5)
        ed.wait_for('Config error')
        ed.wait_for('this-is-not-defined')
        assert any(re.match(r'\s*1\s+reload me', line) for line in ed.text()), ed.text()

        with open(personal, 'w') as f:
            f.write(original)
        ed.keys(CTRL_X, 'c', 'r', delay=0.5)   # the keys still work
        ed.wait_for('Config reloaded')
        ed.quit()


DASHBOARD_MAIN = """int main(void) {
  /* TODO: read the arguments */
  return 0;
}
"""

DASHBOARD_MAKEFILE = """all:
\t@echo dashboard-build-$$((6 * 7))
"""


def dashboard_project(ed):
    """A small C project: a git repository with a Makefile and a TODO."""
    os.makedirs(ed.path('proj'))
    with open(ed.path('proj/main.c'), 'w') as f:
        f.write(DASHBOARD_MAIN)
    with open(ed.path('proj/Makefile'), 'w') as f:
        f.write(DASHBOARD_MAKEFILE)
    if shutil.which('git'):
        subprocess.run(['git', 'init', '-q', ed.path('proj')], check=True)
    else:
        os.makedirs(ed.path('proj/.narval'))  # a project marker all the same


def dashboard_on_start(binary, repo):
    """Started in a project with no file, narval shows *dashboard*: its
    commands (found from the Makefile), git state and TODOs. ENTER on the
    TODO opens main.c at its line; CTRL-x p D comes back, with main.c among
    the recent files; b runs the build in a *run* pane."""
    if not shutil.which('make'):
        raise Skip('needs make')
    with Narval(binary, repo, rows=40, cols=120) as ed:
        dashboard_project(ed)
        ed.start(cwd='proj')
        ed.wait_for('◆ proj')
        ed.wait_for('▸ Commands')
        ed.wait_for('1 b  Build       make')
        ed.wait_for('main.c:2  /* TODO: read the arguments */')
        if shutil.which('git'):
            ed.wait_for('▸ Git')
            ed.wait_for('??  Makefile')
        # TAB from section to section reaches the TODOs; ENTER jumps.
        for _ in range(8):
            if 'TODO: read' in ed.screen.display[ed.screen.cursor.y]:
                break
            ed.keys('\t', delay=0.2)
        assert 'TODO: read' in ed.screen.display[ed.screen.cursor.y], ed.text()
        ed.keys('\r', delay=0.5)
        ed.wait_for('return 0;')
        assert 'TODO: read' in ed.screen.display[ed.screen.cursor.y], ed.text()
        ed.keys(CTRL_X,'p', 'D', delay=0.5)
        ed.wait_for('▸ Recent files')
        lines = ed.text()
        recent = lines.index(next(l for l in lines if l.startswith('▸ Recent files')))
        assert lines[recent + 1].strip() == 'main.c', lines
        ed.keys('b', delay=0.5)
        ed.wait_for('dashboard-build-42')
        ed.quit()


def dashboard_on_switch(binary, repo):
    """A project picked with project-switch (CTRL-x p p) opens on its
    dashboard in find-file's place; a project whose .narval/init.lisp sets
    dashboard-on-switch to #f gets find-file instead."""
    with Narval(binary, repo, rows=40, cols=120) as ed:
        dashboard_project(ed)
        os.makedirs(ed.path('other'))
        with open(ed.path('other/notes.txt'), 'w') as f:
            f.write('outside any project\n')
        with open(ed.path('.narval/projects'), 'w') as f:
            f.write('- %s\n' % ed.path('proj'))
        ed.start('other/notes.txt')
        ed.wait_for('outside any project')
        assert not any('◆ proj' in line for line in ed.text()), ed.text()
        ed.keys(CTRL_X, 'p', 'p', delay=0.5)
        ed.wait_for('proj')
        ed.keys('\r', delay=0.5)
        ed.wait_for('◆ proj')
        ed.wait_for('▸ Commands')
        ed.wait_for('main.c:2  /* TODO: read the arguments */')
        ed.quit()
    with Narval(binary, repo, rows=40, cols=120) as ed:
        dashboard_project(ed)
        os.makedirs(ed.path('proj/.narval'), exist_ok=True)
        with open(ed.path('proj/.narval/init.lisp'), 'w') as f:
            f.write('(define dashboard-on-switch #f)\n')
        os.makedirs(ed.path('other'))
        with open(ed.path('other/notes.txt'), 'w') as f:
            f.write('outside any project\n')
        with open(ed.path('.narval/projects'), 'w') as f:
            f.write('+ %s\n' % ed.path('proj'))
        ed.start('other/notes.txt')
        ed.wait_for('outside any project')
        ed.keys(CTRL_X, 'p', 'p', delay=0.5)
        ed.wait_for('proj')
        ed.keys('\r', delay=0.5)
        ed.wait_for('Makefile')  # find-file lists the project's files
        ed.pump(0.5)
        assert not any('◆ proj' in line for line in ed.text()), ed.text()
        ed.keys('main.c', delay=0.3)
        ed.keys('\r', delay=0.5)
        ed.wait_for('return 0;')
        ed.quit()


def dashboard_extended(binary, repo):
    """dashboard-commands replaces what's found, a package's section shows
    up with dashboard-add-section and ENTER calls its action; q closes."""
    with Narval(binary, repo, rows=40, cols=120) as ed:
        dashboard_project(ed)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write("""
(define dashboard-commands '(("f" "Flash" "echo flashing")))
(dashboard-add-section "extra" "Extra panel"
  (lambda (root)
    (list (string-append "root is " (dashboard--basename root))
          (cons "Say hello" (lambda () (editor-message "hello from the panel"))))))
""")
        ed.start(cwd='proj')
        ed.wait_for('▸ Extra panel')
        ed.wait_for('root is proj')
        ed.wait_for('1 f  Flash       echo flashing')
        assert not any('make' in line for line in ed.text()), ed.text()
        for _ in range(30):
            if 'Say hello' in ed.screen.display[ed.screen.cursor.y]:
                break
            ed.keys(DOWN, delay=0.15)
        ed.keys('\r', delay=0.4)
        ed.wait_for('hello from the panel')
        ed.keys('q', delay=0.4)
        assert not any('▸ Extra panel' in line for line in ed.text()), ed.text()
        ed.quit()



def memory_inspector(binary, repo):
    """CTRL-x m lists the allocation sites; b marks a baseline, after which
    nothing has changed; v shows blocks; ENTER on a site opens its source
    line. Debug builds only (APP_DEBUG): skipped otherwise."""
    with Narval(binary, repo, rows=40, cols=140) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write('int main(void) { return 0; }\n')
        ed.start('t.c')
        ed.wait_for('main')
        ed.keys(CTRL_X, 'm', delay=0.6)
        ed.pump(0.3)
        if 'tracked block' not in ''.join(ed.text()):
            raise Skip('not a debug build (APP_DEBUG)')
        ed.wait_for('per site')
        ed.wait_for('allocated at')
        if sys.platform.startswith('linux') or sys.platform == 'darwin':
            ed.wait_for('process: ')  # the figure the system's monitor shows
        ed.keys('b', delay=0.5)
        ed.wait_for('nothing changed since the baseline')
        ed.keys('v', delay=0.5)
        ed.wait_for('per block')
        ed.keys('B', 'v', delay=0.5)
        ed.wait_for('per site')
        rows = ed.text()
        first = next(i for i, row in enumerate(rows) if 'allocated at' in row) + 1
        site = re.search(r'(\S+):(\d+) \(', rows[first])
        assert site, rows[first]
        ed.keys(*([DOWN] * first), '\r', delay=0.6)
        # The status bar's file and line, not the "file:line" message: a
        # notice can replace that one on the next tick (a checkout with a
        # .narval/init.lisp: "has a project config: project-trust ...").
        ed.wait_for('Ln %s/' % site.group(2))
        status = next(row for row in ed.text() if 'Ln %s/' % site.group(2) in row)
        assert os.path.basename(site.group(1)) in status, status
        ed.quit()

# The command prompt comes filled in with the last command: backspace it away.


def compile_command(ed, command):
    """CTRL-x C c, the filled-in command backspaced away, then `command`."""
    ed.keys(CTRL_X, 'C', 'c', delay=0.5)
    ed.keys(*(['\x7f'] * 60), delay=0.01)
    ed.keys(command, '\r', delay=0.3)


COMPILE_MAKE = 'all:\n\tcc -Wall -c src/main.c -o main.o\n\tcc -Wall -c src/util.c -o util.o\n'
COMPILE_MAIN = '#include <stdio.h>\nint main(void) {\n\tint x = ;\n\treturn y;\n}\n'


def compile_status(ed):
    """The status bar's line and column ("Ln 3/5, Col 11"), as numbers."""
    status = next(row for row in ed.text() if ' Ln ' in row)
    match = re.search(r'Ln (\d+)/\d+, Col (\d+)', status)
    assert match, status
    return int(match.group(1)), int(match.group(2))


def compile_errors(binary, repo):
    """CTRL-x C c runs make in the project's root; the output opens in a
    *compilation* pane without taking the focus and ends with a summary. CTRL-x n
    and N jump between the errors from any buffer and wrap around; ENTER in
    *compilation* opens the place and moves the focus there; q closes the pane.
    Errors in a file that is not open yet (make -k goes on to util.c) still
    land where they say once it is loaded, and lines inserted above an error
    move it along."""
    if not shutil.which('make') or not shutil.which('cc'):
        raise Skip('needs make and cc')
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/src'))
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/Makefile'), 'w') as f:
            f.write('all: main.o util.o\n'
                    '%.o: src/%.c\n\tcc -Wall -c $< -o $@\n')
        with open(ed.path('proj/src/main.c'), 'w') as f:
            f.write(COMPILE_MAIN)
        with open(ed.path('proj/src/util.c'), 'w') as f:
            f.write('int f(void) {\n    return z;\n}\nint g(void) {\n    return w;\n}\n')
        ed.start('proj/src/main.c')
        ed.wait_for('int main')
        compile_command(ed, 'make -k')
        ed.wait_for('Compilation FAILED (exit 2)', seconds=20)
        ed.wait_for('4 errors, 0 warnings')
        assert '[2 panes]' in ''.join(ed.text()), ed.text()
        # The focus stayed in the file.
        assert compile_status(ed) == (1, 1), ed.text()
        # The next error, with its message in the status line.
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[1/4] src/main.c:3:')
        assert compile_status(ed)[0] == 3, ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[2/4] src/main.c:4:')
        assert compile_status(ed)[0] == 4, ed.text()
        # util.c is not open: loading it must not move what was recorded.
        ed.keys(CTRL_X, 'n', delay=0.6)
        ed.wait_for('[3/4] src/util.c:2:')
        assert compile_status(ed)[0] == 2, ed.text()
        assert 'util.c' in ''.join(ed.text()[-4:]), ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[4/4] src/util.c:5:')
        assert compile_status(ed)[0] == 5, ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[1/4] (wrapped)')
        assert compile_status(ed)[0] == 3, ed.text()
        assert 'main.c' in ''.join(ed.text()[-4:]), ed.text()
        ed.keys(CTRL_X, 'N', delay=0.4)
        ed.wait_for('[4/4] (wrapped)')
        # Two lines in front of main.c's errors: they follow.
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[1/4] (wrapped)')
        ed.keys(*([UP] * 6), '\x01', '\r', '\r', delay=0.3)  # top of the file, two new lines
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[2/4] src/main.c:4:')
        assert compile_status(ed)[0] == 6, ed.text()
        ed.keys(CTRL_X, 'N', delay=0.4)
        ed.wait_for('[1/4] src/main.c:3:')
        assert compile_status(ed)[0] == 5, ed.text()
        # CTRL-x C b goes into the output: n there keeps the focus, ENTER
        # opens the file.
        ed.keys(CTRL_X, 'C', 'b', delay=0.4)
        assert '*compilation*' in next(r for r in ed.text() if ' Ln ' in r), ed.text()
        ed.keys('n', delay=0.4)
        ed.wait_for('[2/4]')
        assert '*compilation*' in next(r for r in ed.text() if ' Ln ' in r), ed.text()
        ed.keys('\r', delay=0.4)
        status = next(r for r in ed.text() if ' Ln ' in r)
        assert 'RO' not in status and compile_status(ed)[0] == 6, ed.text()
        ed.keys(CTRL_X, 'C', 'b', delay=0.4)
        ed.keys('q', delay=0.4)
        ed.wait_for('Pane closed')
        assert '[2 panes]' not in ''.join(ed.text())
        ed.keys(CTRL_X, '\x13', delay=0.3)  # save main.c
        ed.quit()


def compile_formats(binary, repo):
    """The places in the output of other tools: a Python traceback, a Rust
    arrow, a Node stack and a path with parentheses, found whatever the
    tool, for files that exist only (no compiler needed)."""
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        os.makedirs(ed.path('proj/src'))
        for name in ('a.py', 'lib.rs', 'app.js', 'Foo.cs'):
            with open(ed.path('proj/src/' + name), 'w') as f:
                f.write(''.join('line %d of %s\n' % (n, name) for n in range(1, 40)))
        with open(ed.path('proj/out.txt'), 'w') as f:
            f.write('Traceback (most recent call last):\n'
                    '  File "src/a.py", line 7, in <module>\n'
                    '    boom()\n'
                    'NameError: boom\n'
                    'error[E0425]: cannot find value `x`\n'
                    ' --> src/lib.rs:12:5\n'
                    '    at run (src/app.js:20:3)\n'
                    'src/Foo.cs(30,9): error CS1002: ; expected\n'
                    'src/nothere.c:5:1: error: gone\n')
        ed.start('proj/src/a.py')
        ed.wait_for('line 1 of a.py')
        compile_command(ed, 'cat out.txt')
        ed.wait_for('Compilation finished (exit 0)', seconds=20)
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[1/4] ')
        assert compile_status(ed)[0] == 7, ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[2/4] ')
        assert compile_status(ed) == (12, 5), ed.text()
        # A stack frame is a note: n goes past it, to the C# error.
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[4/4] ')
        assert compile_status(ed) == (30, 9), ed.text()
        # The frame is a place all the same: ENTER on its row, the one above.
        ed.keys(CTRL_X, 'C', 'b', delay=0.4)
        ed.keys(UP, '\r', delay=0.5)
        ed.wait_for('[3/4] ')
        assert compile_status(ed) == (20, 3), ed.text()
        # A line naming a file that does not exist is no place to jump to.
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[4/4] ')
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[1/4] (wrapped)')
        assert compile_status(ed)[0] == 7, ed.text()
        ed.quit()


def screen_fg(ed, needle):
    """The foreground colour of the first character of the first screen row
    that has `needle` in it (text rows only: not the status line)."""
    rows = ed.screen.display
    for y in range(len(rows) - 3):
        x = rows[y].find(needle)
        if x >= 0:
            return ed.screen.buffer[y][x].fg
    raise AssertionError('%r is not on screen:\n%s' % (needle, '\n'.join(ed.text())))


def compile_output(binary, repo):
    """What the pane makes of raw output: colours of the severities, escape
    sequences and carriage returns taken out of the text (while the place
    still resolves), and a row cap that keeps the editor responsive and the
    errors after it reachable."""
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        os.makedirs(ed.path('proj/src'))
        with open(ed.path('proj/src/a.c'), 'w') as f:
            f.write('int a;\nint b;\nint c = 1 +;\nint d;\n')
        with open(ed.path('proj/levels.sh'), 'w') as f:
            f.write("echo 'src/a.c:1:1: error: it broke'\n"
                    "echo 'src/a.c:2:1: warning: it may break'\n"
                    "echo 'src/a.c:3:1: note: here is why'\n"
                    "echo plain words\n")
        with open(ed.path('proj/raw.sh'), 'w') as f:
            f.write("printf '\\033[1;31msrc/a.c:3:5: error: colourful\\033[0m\\n'\n"
                    "printf 'progress 10%%\\rprogress 55%%\\rprogress 100%%\\n'\n"
                    "printf 'tab\\there\\n'\n")
        ed.start('proj/src/a.c')
        ed.wait_for('int a;')
        compile_command(ed, 'sh levels.sh')
        ed.wait_for('Compilation finished (exit 0): 1 error, 1 warning', seconds=20)
        error = screen_fg(ed, 'src/a.c:1:1')
        warning = screen_fg(ed, 'src/a.c:2:1')
        note = screen_fg(ed, 'src/a.c:3:1')
        plain = screen_fg(ed, 'plain words')
        assert len({error, warning, note}) == 3, (error, warning, note)
        assert plain != error and plain != warning, (plain, error, warning)
        # Raw output.
        compile_command(ed, 'sh raw.sh')
        ed.wait_for('progress 100%', seconds=20)
        shown = ''.join(ed.text())
        assert '\x1b' not in shown and '[1;31m' not in shown and '[0m' not in shown, ed.text()
        assert 'progress 10%progress' not in shown and 'progress 55%' not in shown, ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('colourful')
        assert compile_status(ed) == (3, 5), ed.text()
        ed.quit()
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        os.makedirs(ed.path('proj/src'))
        with open(ed.path('proj/src/a.c'), 'w') as f:
            f.write('int a;\nint b;\nint c = 1 +;\nint d;\n')
        ed.start('proj/src/a.c')
        ed.wait_for('int a;')
        # More rows than the editor keeps: the first are dropped, the error
        # after them is found, and keys are not lost on the way.
        compile_command(ed, "seq 30000; echo 'src/a.c:3:1: error: late'; exit 1")
        ed.wait_for('Compilation FAILED (exit 1)', seconds=60)
        ed.keys('xy', delay=0.3)
        ed.wait_for('xyint a;')
        ed.keys(CTRL_X, 'n', delay=0.5)
        ed.wait_for('[1/1] src/a.c:3:1: error: late')
        assert compile_status(ed)[0] == 3, ed.text()
        pane = ed.text()[:-2]
        assert any('error: late' in row for row in pane), ed.text()
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.quit()


def compile_follow(binary, repo):
    """The unfocused pane follows output that is longer than it is; with
    the cursor moved up inside it, it stays where the reader is. A child
    left running in the background does not hold the summary back."""
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/notes.txt'), 'w') as f:
            f.write('hello\n')
        ed.start('proj/notes.txt')
        ed.wait_for('hello')
        compile_command(ed, 'for i in $(seq 1 60); do echo row$i; sleep 0.05; done')
        ed.wait_for('row60', seconds=20)  # followed to the end, unfocused
        ed.wait_for('Compilation finished (exit 0)')
        assert not any('row1 ' in row or row.endswith('row1') for row in ed.text()), ed.text()
        # Up in the pane, during a run: the rest of the output no longer
        # drags it along.
        compile_command(ed, 'for i in $(seq 1 60); do echo row$i; sleep 0.1; done')
        ed.wait_for('row10')
        ed.keys(CTRL_X, 'C', 'b', delay=0.4)
        ed.keys('a', delay=0.3)  # the top
        ed.wait_for('Compilation finished (exit 0)', seconds=20)
        shown = ed.text()
        assert any('$ for i in' in row for row in shown), shown
        assert not any('row60' in row for row in shown), shown
        ed.keys('z', delay=0.3)  # the bottom: following again
        assert any('row60' in row for row in ed.text()), ed.text()
        ed.quit()
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/notes.txt'), 'w') as f:
            f.write('hello\n')
        ed.start('proj/notes.txt')
        ed.wait_for('hello')
        started = time.time()
        compile_command(ed, 'sleep 30 & echo hi')
        ed.wait_for('Compilation finished (exit 0)', seconds=10)
        assert time.time() - started < 15, 'the summary waited for the background child'
        ed.quit()


def compile_saves(binary, repo):
    """Modified files under the project are written before a run (the build
    sees what is in the editor); a file outside the project is left alone;
    compile-save-first #f turns it off."""
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        os.makedirs(ed.path('other'))
        with open(ed.path('proj/a.txt'), 'w') as f:
            f.write('one\n')
        with open(ed.path('other/b.txt'), 'w') as f:
            f.write('outside\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define (open-outside) (editor-open-file-path "%s"))\n'
                    '(map-key "CTRL-o" open-outside "no-prefix")\n' % ed.path('other/b.txt'))
        ed.start('proj/a.txt')
        ed.wait_for('one')
        ed.keys('A', delay=0.3)  # a.txt: "Aone"
        ed.keys('\x0f', delay=0.5)
        ed.wait_for('outside')
        ed.keys('B', delay=0.3)  # b.txt: "Boutside"
        ed.keys(CTRL_X, 'b', delay=0.5)
        ed.keys('a.txt', '\r', delay=0.5)
        ed.wait_for('Aone')
        compile_command(ed, 'cat a.txt')
        ed.wait_for('Compilation finished (exit 0)', seconds=20)
        ed.wait_for('Aone')
        with open(ed.path('proj/a.txt')) as f:
            assert f.read() == 'Aone\n'
        with open(ed.path('other/b.txt')) as f:
            assert f.read() == 'outside\n', 'a file outside the project was written'
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.keys(CTRL_X, 'k', delay=0.3)
        ed.quit()
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/a.txt'), 'w') as f:
            f.write('one\n')
        with open(ed.path('proj/.narval/init.lisp'), 'w') as f:
            f.write('(define compile-save-first #f)\n')
        ed.start('proj/a.txt')
        ed.wait_for('one')
        ed.keys(CTRL_X, 'p', 't', delay=0.5)
        ed.wait_for('trusted')
        ed.keys('A', delay=0.3)
        compile_command(ed, 'cat a.txt')
        ed.wait_for('Compilation finished (exit 0)', seconds=20)
        with open(ed.path('proj/a.txt')) as f:
            assert f.read() == 'one\n', 'saved although compile-save-first is #f'
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.quit()


def compile_detected_tasks(binary, repo):
    """The task picker without compile-tasks: what the project's files
    say. A package.json's scripts (braces inside them included) and not the
    other objects; an empty scripts object lists nothing; make's targets;
    cargo's commands."""
    with Narval(binary, repo, rows=40, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/notes.txt'), 'w') as f:
            f.write('hello\n')
        with open(ed.path('proj/package.json'), 'w') as f:
            f.write('{\n  "name": "x",\n  "scripts": {\n'
                    '    "lint": "eslint \'src/**/*.{js,ts}\'",\n'
                    '    "build": "echo ${HOME}",\n'
                    '    "test": "echo t"\n'
                    '  },\n  "dependencies": {\n    "left-pad": "1"\n  }\n}\n')
        with open(ed.path('proj/Makefile'), 'w') as f:
            f.write('CC = cc\nall: app\napp:\n\ttrue\nclean:\n\trm -f app\n')
        with open(ed.path('proj/Cargo.toml'), 'w') as f:
            f.write('[package]\nname = "x"\n')
        ed.start('proj/notes.txt')
        ed.wait_for('hello')
        ed.keys(CTRL_X, 'C', 't', delay=0.6)
        ed.wait_for('npm run lint')
        for label in ('npm run build', 'npm test', 'make clean', 'make app', 'cargo build'):
            ed.wait_for(label)
        assert 'left-pad' not in ''.join(ed.text()), ed.text()
        ed.keys('\x1b', delay=0.3)
        ed.quit()
    with Narval(binary, repo, rows=40, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/notes.txt'), 'w') as f:
            f.write('hello\n')
        with open(ed.path('proj/package.json'), 'w') as f:
            f.write('{\n  "scripts": {},\n  "dependencies": {\n    "left-pad": "1",\n'
                    '    "other": "2"\n  }\n}\n')
        with open(ed.path('proj/Makefile'), 'w') as f:
            f.write('all:\n\ttrue\n')
        ed.start('proj/notes.txt')
        ed.wait_for('hello')
        ed.keys(CTRL_X, 'C', 't', delay=0.6)
        ed.wait_for('make')
        assert 'left-pad' not in ''.join(ed.text()), ed.text()
        assert 'npm' not in ''.join(ed.text()), ed.text()
        ed.keys('\x1b', delay=0.3)
        ed.quit()


def compile_directories(binary, repo):
    """make -C into a subdirectory prints paths relative to it; "Entering
    directory" tells where they start. A file name that two directories
    share is the one of the directory make is in."""
    if not shutil.which('make') or not shutil.which('cc'):
        raise Skip('needs make and cc')
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/sub'))
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/Makefile'), 'w') as f:
            f.write('all:\n\t$(MAKE) -w -C sub\n')
        with open(ed.path('proj/sub/Makefile'), 'w') as f:
            f.write('all:\n\tcc -c bad.c -o bad.o\n')
        with open(ed.path('proj/sub/bad.c'), 'w') as f:
            f.write('int a;\nint b;\nint c = ;\n')
        with open(ed.path('proj/bad.c'), 'w') as f:
            f.write('int top;\n')
        ed.start('proj/bad.c')
        ed.wait_for('int top')
        ed.keys(CTRL_X, 'C', 'c', delay=0.5)
        ed.keys('\r', delay=0.3)
        ed.wait_for('Compilation FAILED', seconds=20)
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('[1/')
        assert compile_status(ed)[0] == 3, ed.text()
        assert 'int c' in ''.join(ed.text()), ed.text()
        ed.quit()


def compile_project_settings(binary, repo):
    """A trusted project's .narval/init.lisp sets the command CTRL-x C c
    offers, its directory and its tasks (CTRL-x C t), and a hook hears of the
    end of every run."""
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        os.makedirs(ed.path('proj/sub'))
        with open(ed.path('proj/notes.txt'), 'w') as f:
            f.write('hello\n')
        with open(ed.path('proj/.narval/init.lisp'), 'w') as f:
            f.write('(define compile-command "echo built here")\n'
                    '(define compile-directory "sub")\n'
                    '(define compile-tasks (quote (("t" "Check" "pwd; exit 3")'
                    ' ("b" "Build" "echo second task"))))\n'
                    '(add-hook "compilation-finished" (lambda (command code errors warnings)\n'
                    '  (write-file "%s/hook.txt" (string-append command " " (number->string code) "\\n"))))\n' % ed.path('proj/.narval'))
        ed.start('proj/notes.txt')
        ed.wait_for('hello')
        ed.keys(CTRL_X, 'p', 't', delay=0.5)
        ed.wait_for('trusted')
        ed.keys(CTRL_X, 'C', 'c', delay=0.5)
        ed.wait_for('Compile: echo built here')
        ed.keys('\r', delay=0.3)
        ed.wait_for('Compilation finished (exit 0)', seconds=20)
        ed.wait_for('built here')
        ed.keys(CTRL_X, 'C', 'b', delay=0.3)
        ed.wait_for('proj/sub')  # the directory it ran in
        ed.keys('q', delay=0.3)
        # The picker lists the tasks; the first runs and fails with 3.
        ed.keys(CTRL_X, 'C', 't', delay=0.5)
        ed.wait_for('Check')
        ed.wait_for('Build')
        ed.keys('\r', delay=0.3)
        ed.wait_for('Compilation FAILED (exit 3)', seconds=20)
        # recompile: the same command again.
        ed.keys(CTRL_X, 'C', 'r', delay=0.5)
        ed.wait_for('Compilation FAILED (exit 3)')
        deadline = 5
        hook = ed.path('proj/.narval/hook.txt')
        for _ in range(deadline * 4):
            if os.path.exists(hook):
                break
            ed.pump(0.25)
        with open(hook) as f:
            assert f.read() == 'pwd; exit 3 3\n'
        ed.quit()


def compile_kill(binary, repo):
    """CTRL-x C k ends a command that is still running, and the editor stays
    usable while it runs."""
    with Narval(binary, repo, rows=30, cols=110) as ed:
        os.makedirs(ed.path('proj/.narval'))
        with open(ed.path('proj/notes.txt'), 'w') as f:
            f.write('hello\n')
        ed.start('proj/notes.txt')
        ed.wait_for('hello')
        compile_command(ed, 'echo started; sleep 60')
        ed.wait_for('started')
        ed.keys('abc', delay=0.3)  # typing still works
        ed.wait_for('abchello')
        ed.keys(CTRL_X, 'C', 'k', delay=0.5)
        ed.wait_for('Compilation killed')
        # Starting a command while one runs replaces it.
        compile_command(ed, 'sleep 60')
        compile_command(ed, 'echo replaced')
        ed.wait_for('Compilation finished (exit 0)', seconds=20)
        # Quitting with one still running ends it.
        compile_command(ed, 'sleep 60')
        ed.wait_for('$ sleep 60')
        ed.quit()


TESTS = [
    ('breakpoint-gutter', breakpoint_gutter),
    ('pane-cursors', pane_cursors),
    ('mouse-wheel-and-click', mouse_wheel_and_click),
    ('mouse-split-panes', mouse_split_panes),
    ('close-panes', close_panes),
    ('daemon-mouse', daemon_mouse),
    ('debugger-gdb', debugger_gdb),
    ('debugger-attach', debugger_attach),
    ('debugger-lldb', debugger_lldb),
    ('debugger-python-in-terminal', debugger_python_in_terminal),
    ('debugger-over-tcp', debugger_over_tcp),
    ('debugger-logpoints', debugger_logpoints),
    ('debugger-exceptions', debugger_exceptions),
    ('debugger-watches', debugger_watches),
    ('terminal-app-shift-function-keys', terminal_app_shift_function_keys),
    ('modified-keys', modified_keys),
    ('terminal-modified-keys', terminal_modified_keys),
    ('tab-completion-list', tab_completion_list),
    ('project-root-start', project_root_start),
    ('lsp-install', lsp_install),
    ('lsp-install-declined', lsp_install_declined),
    ('terminal-alternate-screen', terminal_alternate_screen),
    ('terminal-unbound-chord', terminal_unbound_chord),
    ('terminal-quit-ignored-hangup', terminal_quit_ignored_hangup),
    ('terminal-vim', terminal_vim),
    ('terminal-colors', terminal_colors),
    ('terminal-wide-characters', terminal_wide_characters),
    ('terminal-wrap', terminal_wrap),
    ('terminal-fast-typing', terminal_fast_typing),
    ('daemon-in-background', daemon_in_background),
    ('daemon-started-by-client', daemon_started_by_client),
    ('daemon-window-directory', daemon_window_directory),
    ('daemon-stop-signals', daemon_stop_signals),
    ('daemon-prompt-other-windows', daemon_prompt_other_windows),
    ('daemon-debug-per-project', daemon_debug_per_project),
    ('terminal-long-burst', terminal_long_burst),
    ('stm32-build-and-flash', stm32_build_and_flash),
    ('stm32-build-failure-stops', stm32_build_failure_stops),
    ('stm32-project-settings', stm32_project_settings),
    ('stm32-debug', stm32_debug),
    ('debug-log-buffer', debug_log_buffer),
    ('config-reload', config_reload),
    ('dashboard-on-start', dashboard_on_start),
    ('dashboard-on-switch', dashboard_on_switch),
    ('dashboard-extended', dashboard_extended),
    ('memory-inspector', memory_inspector),
    ('compile-errors', compile_errors),
    ('compile-formats', compile_formats),
    ('compile-output', compile_output),
    ('compile-follow', compile_follow),
    ('compile-saves', compile_saves),
    ('compile-detected-tasks', compile_detected_tasks),
    ('compile-directories', compile_directories),
    ('compile-project-settings', compile_project_settings),
    ('compile-kill', compile_kill),
]


def main():
    """pty_tests.py --list prints the tests' names (meson.build makes one
    test of each); pty_tests.py BINARY REPO [NAME...] runs the named tests,
    or all of them."""
    if sys.argv[1:] == ['--list']:
        print('\n'.join(name for name, _ in TESTS))
        return 0
    if pty_harness.pyte is None:
        print('pty tests skipped: pyte is not installed (python3-pyte)')
        return 77
    binary, repo, names = sys.argv[1], sys.argv[2], sys.argv[3:]
    known = dict(TESTS)
    unknown = [name for name in names if name not in known]
    if unknown:
        print('no such test: %s' % ', '.join(unknown))
        return 2
    tests = [(name, known[name]) for name in names] if names else TESTS
    return run_tests(tests, binary, repo)


if __name__ == '__main__':
    sys.exit(main())
