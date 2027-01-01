#!/usr/bin/env python3
"""Headless tests that look at narval's screen: the editor runs in a
pseudo-terminal (tools/pty_harness.py) and pyte emulates the terminal.

    tools/pty_tests.py NARVAL_BINARY REPO_DIR [TEST...]
    tools/pty_tests.py --list

POSIX only. Exits 77 (meson's "skipped") when pyte isn't installed
(python3-pyte, or pip install pyte). A test that needs a program the
machine doesn't have (less, vim) is skipped on its own.
"""
import json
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
UP = '\x1b[A'
DOWN = '\x1b[B'
RIGHT = '\x1b[C'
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
    """A line typed into the terminal pane in one burst arrives whole."""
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


def mouse_select(binary, repo):
    """Dragging selects from where the button went down to the pointer
    (backwards too), a double click takes a word, a triple click the line,
    Shift+click extends the selection, and a plain click drops it. The
    selection is the region: CTRL-w cuts it."""
    def press(row, col, extra=0):
        return '\x1b[<%d;%d;%dM' % (extra, col, row)

    def release(row, col):
        return '\x1b[<0;%d;%dm' % (col, row)

    def drag(row, col):
        return '\x1b[<32;%d;%dM' % (col, row)

    with Narval(binary, repo) as ed:
        with open(ed.path('s.txt'), 'w') as f:
            f.write('alpha beta gamma\nsecond line here\nthird line\n')
        ed.start('s.txt')
        ed.wait_for('third line')
        # The text starts at screen column 7 (1-based): after the gutter.
        ed.keys(press(1, 13), drag(1, 15), drag(2, 12), release(2, 12), delay=0.1)
        ed.pump(0.2)
        ed.keys('\x17', delay=0.2)  # CTRL-w
        lines = [line[6:].rstrip() for line in ed.text()[:2]]
        assert lines == ['alpha d line here', 'third line'], lines
        ed.keys(CTRL_X, 'u', delay=0.2)
        # Backwards, and from another line.
        ed.keys(press(2, 12), drag(1, 9), release(1, 9), delay=0.1)
        ed.pump(0.2)
        ed.keys('\x17', delay=0.2)
        lines = [line[6:].rstrip() for line in ed.text()[:2]]
        assert lines == ['ald line here', 'third line'], lines
        ed.keys(CTRL_X, 'u', delay=0.2)
        # A double click: the word under the pointer.
        ed.keys(press(2, 15), release(2, 15), press(2, 15), release(2, 15), delay=0.03)
        ed.pump(0.3)
        ed.keys('\x17', delay=0.2)
        assert ed.text()[1][6:].rstrip() == 'second  here', ed.text()[1]
        ed.keys(CTRL_X, 'u', delay=0.2)
        # A triple click: the whole line, newline included.
        ed.keys(press(2, 15), release(2, 15), press(2, 15), release(2, 15),
                press(2, 15), release(2, 15), delay=0.03)
        ed.pump(0.3)
        ed.keys('\x17', delay=0.2)
        assert ed.text()[1][6:].rstrip() == 'third line', ed.text()[1]
        ed.keys(CTRL_X, 'u', delay=0.2)
        # Shift+click extends from the cursor.
        ed.keys(press(1, 7), release(1, 7), delay=0.1)
        ed.pump(0.5)
        ed.keys(press(1, 13, 4), release(1, 13), delay=0.1)
        ed.pump(0.2)
        ed.keys('\x17', delay=0.2)
        assert ed.text()[0][6:].rstrip() == 'beta gamma', ed.text()[0]
        ed.keys(CTRL_X, 'u', delay=0.2)
        # A plain click drops the selection: nothing left to cut.
        ed.keys(press(1, 7), drag(1, 11), release(1, 11), delay=0.1)
        ed.pump(0.5)
        ed.keys(press(2, 7), release(2, 7), delay=0.1)
        ed.pump(0.2)
        ed.keys('\x17', delay=0.2)
        assert ed.text()[0][6:].rstrip() == 'alpha beta gamma', ed.text()[0]
        ed.quit()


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
    """CTRL-x à closes the pane you're in: the pane it was split from
    grows back over it and takes focus, the buffer stays open. CTRL-x &
    keeps only the pane you're in, with its own scroll."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        with open(ed.path('p.txt'), 'w') as f:
            f.write(''.join('line %d\n' % i for i in range(1, 101)))
        ed.start('p.txt')
        ed.wait_for('line 20')
        ed.keys(CTRL_X, '"', delay=0.4)      # left | right, right focused
        ed.keys(CTRL_X, 'é', delay=0.4)      # right split top/bottom
        assert '[3 panes]' in ed.text()[-2], ed.text()[-2]
        assert any('├' in line for line in ed.text()), ed.text()
        ed.keys(CTRL_X, 'à', delay=0.4)      # the bottom-right one goes
        lines = ed.text()
        assert '[2 panes]' in lines[-2], lines[-2]
        assert not any('├' in line for line in lines), lines
        assert all('│' in line for line in lines[:-2]), lines  # full height
        ed.keys('Q', delay=0.3)              # focus is in the top-right one
        assert ed.screen.cursor.x > 50, ed.screen.cursor.x
        ed.keys(CTRL_X, 'à', delay=0.4)
        lines = ed.text()
        assert not any('│' in line for line in lines[:-2]), lines
        assert lines[0].endswith('Qline 1'), lines[0]  # p.txt still open
        ed.keys(CTRL_X, 'à', delay=0.4)
        ed.wait_for('Only one pane')
        ed.keys(CTRL_X, '"', delay=0.4)      # right focused again
        ed.keys(*([DOWN] * 60), delay=0.4)   # scrolled down to line 61
        ed.keys(CTRL_X, 'o', delay=0.3)      # left: still at the top
        ed.keys(CTRL_X, 'o', delay=0.3)      # back to the right one
        ed.keys(CTRL_X, '&', delay=0.4)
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


def debugger_attach_lldb(binary, repo):
    """Attaching lldb-dap to a running program: the sourceMap of the c
    package (/tmp is /private/tmp) reaches the attach request too, so a
    breakpoint in a file under /tmp is found; stopping detaches."""
    if sys.platform != 'darwin' or not shutil.which('cc'):
        raise Skip('macOS only')
    if subprocess.run(['xcrun', '-f', 'lldb-dap'], capture_output=True).returncode != 0:
        raise Skip('no lldb-dap (Xcode command line tools)')
    with Narval(binary, repo, rows=30, cols=120) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(ATTACHEE.replace('#include <sys/prctl.h>\n', '')
                    .replace('  prctl(PR_SET_PTRACER, (unsigned long)-1);\n', ''))
        subprocess.run(['cc', '-g', '-O0', '-o', ed.path('t'), ed.path('t.c')],
                       check=True)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "c")\n')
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


def debugger_lldb_messages(binary, repo):
    """CTRL-x B s during a live session says so at once, without asking for
    a program; a watch out of scope shows lldb's reason, not its preamble."""
    if sys.platform != 'darwin' or not shutil.which('cc'):
        raise Skip('macOS only')
    if subprocess.run(['xcrun', '-f', 'lldb-dap'], capture_output=True).returncode != 0:
        raise Skip('no lldb-dap (Xcode command line tools)')
    with Narval(binary, repo, rows=30, cols=140) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(DEBUGGEE)
        subprocess.run(['cc', '-g', '-O0', '-o', ed.path('t'), ed.path('t.c')],
                       check=True)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "c")\n')
        ed.start('t.c')
        ed.wait_for('square')
        ed.keys(DOWN, DOWN, *DEBUG, 'b')
        ed.keys(*DEBUG, 'c')
        ed.wait_for('Debug program:')
        ed.write(ed.path('t') + '\r')
        ed.wait_for('Arguments:')
        ed.write('\r')
        ed.wait_for('stopped (breakpoint)', 20)
        ed.keys(*DEBUG, 's', delay=0.5)
        ed.wait_for('already running')
        assert not any('Debug program' in line for line in ed.text()), ed.text()
        ed.keys(*DEBUG, 'a', delay=0.5)
        assert not any('Attach to' in line for line in ed.text()), ed.text()
        ed.keys(*DEBUG, 'w', delay=0.3)
        ed.write('total\r')       # main's, and the program is in square
        ed.wait_for("total = use of undeclared identifier 'total'")
        assert not any('pure C' in line for line in ed.text()), ed.text()
        ed.keys(*DEBUG, 'q', delay=0.5)
        ed.wait_for('Debug session ended')
        ed.quit()


STDIN_PROGRAM = """#include <stdio.h>
int main(void) {
  char name[64] = "";
  printf("name? ");
  fflush(stdout);
  if (scanf("%63s", name) != 1)
    puts("EOF");
  printf("hello %s\\n", name);
  return 0;
}
"""


def lldb_needs_xcode(binary):
    if sys.platform != 'darwin' or not shutil.which('cc'):
        raise Skip('macOS only')
    if subprocess.run(['xcrun', '-f', 'lldb-dap'], capture_output=True).returncode != 0:
        raise Skip('no lldb-dap (Xcode command line tools)')


def debugger_lldb_stdin(binary, repo):
    """A program reading stdin, debugged with lldb-dap: in the default
    console nothing is typed to it, and after a few seconds the editor says
    so; asking for a terminal pane either works or, where macOS refuses the
    attach to Xcode's lldb-dap, says why and what to do."""
    lldb_needs_xcode(binary)
    with Narval(binary, repo, rows=30, cols=140) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(STDIN_PROGRAM)
        subprocess.run(['cc', '-g', '-O0', '-o', ed.path('t'), ed.path('t.c')],
                       check=True)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "c")\n'
                    '(define (debug-in-terminal) (debug-start \'(("program" . "%s")'
                    ' ("console" . "integratedTerminal"))))\n' % ed.path('t'))
        ed.start('t.c')
        ed.wait_for('scanf')
        ed.keys(*DEBUG, 'c')
        ed.wait_for('Debug program:')
        ed.write(ed.path('t') + '\r')
        ed.wait_for('Arguments:')
        ed.write('\r')
        ed.wait_for("stdin isn't connected", 20)
        ed.keys(*DEBUG, 'q', delay=0.5)
        ed.wait_for('Debug session ended')
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'debug-in-terminal', delay=0.02)
        ed.keys('\r', delay=0.3)
        for _ in range(200):
            lines = ed.text()
            if any('*debuggee*' in line for line in lines) and \
               any(line.startswith('name?') for line in lines):
                break   # it works here: nothing to explain
            if any("macOS won't let lldb attach" in line for line in lines):
                ed.keys(*DEBUG, 'o', delay=0.5)
                ed.wait_for('lldb-dap-copy.sh')
                break
            ed.pump(0.1)
        else:
            raise AssertionError('neither the terminal nor the explanation:\n'
                                 + '\n'.join(ed.text()))
        ed.keys('\x1b', delay=0.3)
        ed.keys(*DEBUG, 'q', delay=0.5)
        ed.quit()


def debugger_lldb_terminal(binary, repo):
    """The program in a terminal pane with lldb-dap: tools/lldb-dap-copy.sh
    makes the copy lldb can attach to, and the program reads what is typed
    in *debuggee*."""
    lldb_needs_xcode(binary)
    with Narval(binary, repo, rows=30, cols=140) as ed:
        with open(ed.path('t.c'), 'w') as f:
            f.write(STDIN_PROGRAM)
        subprocess.run(['cc', '-g', '-O0', '-o', ed.path('t'), ed.path('t.c')],
                       check=True)
        copy = subprocess.run([os.path.join(repo, 'tools', 'lldb-dap-copy.sh'),
                               ed.path('lldb-dap')], capture_output=True, text=True)
        if copy.returncode != 0:
            raise Skip('no copy of lldb-dap: ' + copy.stderr.strip())
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define LSP #f)\n(add-package "c")\n'
                    '(dap-adapter "c2" "%s" c--lldb-launch)\n'
                    '(define (debug-in-terminal) (debug-start \'(("adapter" . "c2")'
                    ' ("program" . "%s") ("console" . "integratedTerminal"))))\n'
                    % (copy.stdout.strip(), ed.path('t')))
        ed.start('t.c')
        ed.wait_for('scanf')
        ed.keys(*([DOWN] * 5), *DEBUG, 'b')
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'debug-in-terminal', delay=0.02)
        ed.keys('\r', delay=0.3)
        ed.wait_for('*debuggee*', 30)
        for _ in range(200):
            if any(line.startswith('name?') for line in ed.text()):
                break
            ed.pump(0.1)
        ed.write('bob\r')
        ed.wait_for('stopped (breakpoint)', 20)
        ed.keys('\x1b', delay=0.3)
        ed.keys(*DEBUG, 'c')
        ed.wait_for('hello bob', 20)
        ed.wait_for('exited with code 0', 20)
        ed.quit()


def prompt_wide_characters(binary, repo):
    """A prompt whose text has wide characters (emoji, two cells each) is
    clipped to the width of the screen in cells: it used to run past the
    last column, wrap, and scroll the screen up at every key."""
    with Narval(binary, repo, rows=12, cols=60) as ed:
        with open(ed.path('long.txt'), 'w') as f:
            f.write(''.join('line %d  some text to scroll through\n' % i
                            for i in range(1, 31)))
        ed.start('long.txt')
        ed.wait_for('line 5')
        before = ed.text()
        ed.keys(CTRL_X, 'f', delay=0.5)
        ed.write('a\U0001F600' * 40)
        ed.pump(1)
        lines = ed.text()
        assert lines[:9] == before[:9], '\n'.join(lines)   # nothing scrolled
        assert lines[-1].startswith('Open : '), lines[-1]
        assert sum(1 for line in lines if line.startswith('Open :')) == 1, lines
        ed.keys('\x1b', delay=0.3)
        ed.quit()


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
                '\x1b[97;6u', '\x1b\x1b[15~', '\x1bj', '\x1b[1;5C', 'y', delay=0.3)
        # Unbound: Alt+j types "j", Ctrl+Right moves right like Right.
        ed.wait_for('ABCDEFGHjy')
        for _ in range(10):
            ed.keys(CTRL_X, 'u', delay=0.1)
        ed.quit()
        ed.pump(0.2)
        assert ed.output.rfind(b'\x1b[>4;0m') > ed.output.rfind(b'\x1b[>4;1m')


def super_keys(binary, repo):
    """Cmd / the Windows key, from a terminal that sends it (kitty's CSI u),
    binds as SUPER-; unbound, it types nothing."""
    with Narval(binary, repo) as ed:
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(map-key "SUPER-s" \'(editor-insert-char "A") "no-prefix")'
                    '\n(map-key "SUPER-ARROW-LEFT" \'(editor-insert-char "B") "no-prefix")'
                    '\n(map-key "SUPER-SHIFT-p" \'(editor-insert-char "C") "no-prefix")\n')
        with open(ed.path('k.txt'), 'w') as f:
            f.write('\n')
        ed.start('k.txt')
        ed.wait_for('k.txt')
        ed.keys('\x1b[115;9u', '\x1b[1;17D', '\x1b[112;10u', '\x1b[120;9u', 'y', delay=0.3)
        ed.wait_for('ABCy')
        # In a prompt too, an unbound one types nothing.
        ed.keys(CTRL_X, 'f', 'o', '\x1b[120;9u', 'k.txt', '\r', delay=0.3)
        ed.wait_for('ok.txt')
        ed.keys(CTRL_X, 'k', delay=0.3)
        for _ in range(4):
            ed.keys(CTRL_X, 'u', delay=0.1)
        ed.quit()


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
        # Cmd+s first: it is not sent to the program.
        ed.keys('\x1b[115;9u', '\x1bj', '\x1b[1;5D', '\x1b[27;5;49~', '\x1b\x01', delay=0.2)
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


def editor_wait_standalone(binary, repo):
    """narval -w with no daemon running is the plain editor: `+LINE` puts
    the cursor on that line, the exit status is 0 once it is quit, and 1
    after M-x editor-abort (what makes `git commit` give up)."""
    name = daemon_name('nowait')
    with Narval(binary, repo) as ed:
        with open(ed.path('a.txt'), 'w') as f:
            f.write(''.join('line %d\n' % n for n in range(1, 121)))
        ed.start('-w', '--name=' + name, '+90', 'a.txt')
        ed.wait_for('line 90')
        assert not any(line.strip() == 'line 1' for line in ed.text()), ed.text()[:3]
        ed.keys('X', delay=0.2)
        ed.keys(CTRL_X, '\x13', delay=0.4)  # saved
        ed.quit()
        with open(ed.path('a.txt')) as f:
            assert 'Xline 90\n' in f.read()
    with Narval(binary, repo) as ed:
        with open(ed.path('b.txt'), 'w') as f:
            f.write('beta\n')
        # sudoedit puts "--" before the names
        ed.start('-w', '--', 'b.txt')
        ed.wait_for('beta')
        ed.keys('Z', delay=0.2)
        ed.keys('\x1bx', delay=0.4)
        ed.keys(*'editor-abort', delay=0.02)
        ed.keys('\r', delay=0.3)
        status = ed.wait_exit(10)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 1, status
        with open(ed.path('b.txt')) as f:
            assert f.read() == 'beta\n'


def editor_wait_daemon(binary, repo):
    """narval -w with a daemon running opens a window on it and ends when
    the window is closed, so `git commit` and sudoedit wait for it. Quitting
    with the file unsaved asks first; what is given up on doesn't linger in
    the daemon; M-x editor-abort ends it with status 1."""
    name = daemon_name('wait')
    with Narval(binary, repo) as ed:
        try:
            with open(ed.path('msg.txt'), 'w') as f:
                f.write(''.join('line %d\n' % n for n in range(1, 121)))
            rc, out = ed.run('--daemon=' + name)
            assert rc == 0, out
            # Saved, then quit: status 0 and the file as saved.
            ed.status = None  # of the window before
            ed.start('-w', '--name=' + name, '+100', 'msg.txt')
            ed.wait_for('Someone waits for this file')
            ed.wait_for('line 100')
            ed.keys('X', delay=0.2)
            ed.keys(CTRL_X, '\x13', delay=0.4)
            ed.keys(CTRL_X, '\x03', delay=0.4)
            status = ed.wait_exit(10)
            assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status
            with open(ed.path('msg.txt')) as f:
                assert 'Xline 100\n' in f.read()
            # Unsaved: asked first, then the changes are left out.
            ed.status = None  # of the window before
            ed.start('-w', '--name=' + name, 'msg.txt')
            ed.wait_for('Someone waits for this file')
            ed.keys('Y', delay=0.2)
            ed.keys(CTRL_X, '\x03', delay=0.4)
            ed.wait_for('unsaved changes')
            assert os.waitpid(ed.pid, os.WNOHANG)[0] == 0, 'quit without asking'
            ed.keys(CTRL_X, '\x03', delay=0.4)
            status = ed.wait_exit(10)
            assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status
            with open(ed.path('msg.txt')) as f:
                assert 'Y' not in f.read()
            # Nothing of it is left in the daemon: a plain window has only
            # the splash.
            ed.status = None  # of the window before
            ed.start('-c', '--name=' + name)
            ed.wait_for('closes this window')
            ed.keys(CTRL_X, 'b', delay=0.4)
            assert not any('msg.txt' in line for line in ed.text()), ed.text()
            ed.keys('\x1b', delay=0.3)
            ed.quit()
            # Given up: status 1.
            ed.status = None  # of the window before
            ed.start('-w', '--name=' + name, 'msg.txt')
            ed.wait_for('Someone waits for this file')
            ed.keys('\x1bx', delay=0.4)
            ed.keys(*'editor-abort', delay=0.02)
            ed.keys('\r', delay=0.3)
            status = ed.wait_exit(10)
            assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 1, status
            # -c still stays a plain window: no waiting semantics.
            ed.status = None  # of the window before
            ed.start('-c', '--name=' + name, 'msg.txt')
            ed.wait_for('closes this window')
            ed.quit()
        finally:
            ed.run('--kill', '--force', '--name=' + name)


def command_line_help(binary, repo):
    """`narval --help` and `-h` print the usage and exit 0, `--version` and
    `-v` the version: nothing is opened (no file called --help)."""
    with Narval(binary, repo) as ed:
        for flag in ('--help', '-h'):
            code, out = ed.run(flag)
            assert code == 0, (flag, code, out)
            assert out.startswith('Usage: narval'), (flag, out)
            for option in ('--wait', '--daemon', '--client', '--kill', '--name',
                           '--no-config', '--sync-packages', '--version', '--help',
                           '+LINE', '--  '):
                assert option in out, (flag, option, out)
            assert not os.path.exists(ed.path(flag)), flag
        for flag in ('--version', '-v'):
            code, out = ed.run(flag)
            assert code == 0 and out.startswith('Narval '), (flag, code, out)
        # help wins over what else is on the line, even a bad option
        code, out = ed.run('a.txt', '--bogus', '--help')
        assert code == 0 and out.startswith('Usage: narval'), (code, out)
        assert not os.path.exists(ed.path('a.txt'))


def command_line_unknown_option(binary, repo):
    """An option narval doesn't have is an error naming it, with a hint, and
    a non-zero status: no editor starts and no file of that name is made."""
    with Narval(binary, repo) as ed:
        for args in (('--bogus',), ('-x',), ('a.txt', '--frobnicate=1'),
                     ('--name',), ('-cx',)):
            code, out = ed.run(*args)
            assert code != 0, (args, code, out)
            assert out.startswith('narval: '), (args, out)
            assert 'narval --help' in out or '--name=NAME' in out, (args, out)
            if args[0].startswith('--bog') or args[0] == '-x':
                assert "'%s'" % args[0] in out, (args, out)
            for name in ('--bogus', '-x', 'a.txt', '--frobnicate=1', '--name', '-cx'):
                assert not os.path.exists(ed.path(name)), (args, name)


def command_line_double_dash(binary, repo):
    """After `--` everything is a file name, even --help; `+LINE` still
    puts the cursor on that line."""
    with Narval(binary, repo) as ed:
        with open(ed.path('--help'), 'w') as f:
            f.write('this is the odd file\n')
        ed.start('--', '--help')
        ed.wait_for('this is the odd file')
        assert not any('Usage: narval' in line for line in ed.text())
        ed.quit()
    with Narval(binary, repo) as ed:
        with open(ed.path('a.txt'), 'w') as f:
            f.write(''.join('row %d\n' % n for n in range(1, 101)))
        ed.start('+60', 'a.txt')
        ed.wait_for('row 60')
        assert not any(line.strip() == 'row 1' for line in ed.text()), ed.text()[:3]
        ed.quit()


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


def cursor_row_of(ed, needle):
    """The screen row of the first line holding `needle`."""
    for row, line in enumerate(ed.text()):
        if needle in line:
            return row
    raise AssertionError('%r is not on the screen:\n%s' % (needle, '\n'.join(ed.text())))


def start_fake_lsp(ed, extra_lisp='', log=None):
    """Registers tools/fake_lsp_server.py for .zz files and answers the
    start questions, so a .zz file has a running language server."""
    server = os.path.join(ed.repo, 'tools', 'fake_lsp_server.py')
    command = '"python3" "%s"' % server
    if log:
        command += ' "%s"' % log
    with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
        f.write('\n(lsp-server "zz" "zz" %s)\n%s\n' % (command, extra_lisp))


def answer_fake_lsp_start(ed):
    ed.wait_for('Start the python3 language server for this project? (y/n)')
    ed.write('y\r')
    ed.wait_for('Project root:')
    ed.write('\r')
    ed.pump(1.5)  # initialize


def lsp_snippet_completion(binary, repo):
    """A completion that is a snippet: accepting it inserts the text with the
    first argument selected, TAB moves to the next one, typing replaces the
    selected text, and the last TAB leaves the cursor after the call."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        log = ed.path('caps.json')
        with open(ed.path('c.zz'), 'w') as f:
            f.write('\n')
        start_fake_lsp(ed, log=log)
        ed.start('c.zz')
        answer_fake_lsp_start(ed)
        assert '"snippetSupport": true' in open(log).read(), open(log).read()
        ed.keys('g', 'r', 'e')
        ed.wait_for('greet')
        ed.write('\r')  # accept
        ed.wait_for('greet(name, times)')
        ed.keys('\t')  # on to "times"
        ed.keys('3')  # replaces it
        ed.wait_for('greet(name, 3)')
        ed.keys('\t', ';')  # past the ")"
        ed.wait_for('greet(name, 3);')
        assert not any('${' in line or '$1' in line for line in ed.text()), ed.text()
        ed.quit()


def lsp_snippets_off(binary, repo):
    """(define LSP-SNIPPETS #f): the server is told snippets aren't
    understood, and accepting a completion inserts plain text."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        log = ed.path('caps.json')
        with open(ed.path('c.zz'), 'w') as f:
            f.write('\n')
        start_fake_lsp(ed, '(define LSP-SNIPPETS #f)', log=log)
        ed.start('c.zz')
        answer_fake_lsp_start(ed)
        assert '"snippetSupport": false' in open(log).read(), open(log).read()
        ed.keys('g', 'r', 'e')
        ed.wait_for('greet')
        ed.write('\r')
        ed.pump(0.5)
        ed.keys('!')
        ed.wait_for('greet!')
        ed.quit()


def jump_list(binary, repo):
    """Go to definition lands in another file; ALT-a goes back to where the
    cursor was and ALT-z forward again (CTRL-x p o / CTRL-x p i too)."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        with open(ed.path('a.zz'), 'w') as f:
            f.write('alpha one\nalpha two\nalpha three\n')
        with open(ed.path('b.zz'), 'w') as f:
            f.write('beta one\nbeta two\nbeta three\n')
        start_fake_lsp(ed)
        ed.start('a.zz')
        answer_fake_lsp_start(ed)
        ed.keys('\x1b[B', '\x1b[B')  # down to "alpha three"
        ed.keys(CTRL_X, 'p', 'd', delay=0.3)  # definition: b.zz, line 3
        ed.wait_for('beta three')
        assert not any('alpha one' in line for line in ed.text()), ed.text()
        ed.keys('\x1ba')  # ALT-a
        ed.wait_for('alpha one')
        assert not any('beta one' in line for line in ed.text()), ed.text()
        assert ed.screen.cursor.y == cursor_row_of(ed, 'alpha three'), (ed.screen.cursor.y, ed.text())
        ed.keys('\x1bz')  # ALT-z
        ed.wait_for('beta one')
        ed.keys(CTRL_X, 'p', 'o', delay=0.3)  # the same as ALT-a
        ed.wait_for('alpha one')
        ed.keys(CTRL_X, 'p', 'i', delay=0.3)
        ed.wait_for('beta one')
        # Nowhere further to go forward: the message says so.
        ed.keys('\x1bz')
        ed.wait_for('nothing ahead')
        ed.quit()


def jump_list_references(binary, repo):
    """The references list opens in *search*: ALT-a there goes back to where
    it was asked; so does ALT-a from the file ENTER opened."""
    with Narval(binary, repo, rows=30, cols=100) as ed:
        with open(ed.path('a.zz'), 'w') as f:
            f.write('alpha one\nalpha two\nalpha three\n')
        with open(ed.path('b.zz'), 'w') as f:
            f.write('beta one\nbeta two\nbeta three\n')
        start_fake_lsp(ed)
        ed.start('a.zz')
        answer_fake_lsp_start(ed)
        ed.keys('\x1b[B')  # down to "alpha two"
        ed.keys(CTRL_X, 'p', 'f', delay=0.3)  # references: *search*
        ed.wait_for('*search*')
        ed.keys('\x1ba')  # ALT-a, inside the list
        ed.wait_for('alpha one')
        assert any('Ln 2/3' in line for line in ed.text()), ed.text()  # a.zz, line 2
        assert ed.screen.cursor.y == cursor_row_of(ed, 'alpha two'), (ed.screen.cursor.y, ed.text())
        # The same list, and ENTER on a hit: beta two, ALT-a to alpha two.
        ed.keys(CTRL_X, 'p', 'f', delay=0.3)
        ed.wait_for('*search*')
        ed.keys('\r')
        ed.wait_for('beta one')
        ed.keys('\x1ba')
        ed.wait_for('alpha one')
        assert ed.screen.cursor.y == cursor_row_of(ed, 'alpha two'), (ed.screen.cursor.y, ed.text())
        ed.quit()


def flags_project(ed, config):
    """proj/: a.c includes inc/foo.h and calls b.c's helper, built with no
    compile_commands.json; .narval/init.lisp holds `config`."""
    files = {
        'src/a.c': '#include "foo.h"\nint main(void) { return helper(FOO); }\n',
        'src/b.c': '#include "foo.h"\n\n\nint helper(int x) { return x; }\n',
        'inc/foo.h': 'int helper(int x);\n',
        'notes.txt': 'some notes\n',
        '.narval/init.lisp': '(define LSP-ROOT "")\n' + config,
    }
    with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
        f.write('\n(add-package "c")\n')
    for name, text in files.items():
        os.makedirs(os.path.dirname(ed.path('proj/' + name)), exist_ok=True)
        with open(ed.path('proj/' + name), 'w') as f:
            f.write(text)


def trust_and_open(ed, file, shows):
    ed.start('proj/notes.txt')
    ed.wait_for('some notes')
    ed.keys(CTRL_X, 'p', 't', delay=0.5)
    ed.wait_for('trusted')
    open_file(ed, file, shows)


def open_file(ed, file, shows):
    ed.keys(CTRL_X, 'f', delay=0.4)
    ed.wait_for('Open :')
    ed.write(file.split('/', 1)[1] + '\r')  # from the project's root
    ed.wait_for(shows)


def project_config(ed, config):
    """Rewrites the project's settings and loads them (CTRL-x p t)."""
    with open(ed.path('proj/.narval/init.lisp'), 'w') as f:
        f.write('(define LSP-ROOT "")\n' + config)
    ed.keys(CTRL_X, 'p', 't', delay=0.5)


def wait_until(ed, check, what, seconds=10):
    end = time.time() + seconds * pty_harness.TIME_SCALE
    while time.time() < end:
        found = check()
        if found:
            return found
        ed.pump(0.1)
    raise AssertionError('%s never happened; the screen:\n%s' % (what, '\n'.join(ed.text())))


def compile_flags_sent(binary, repo):
    """COMPILE-FLAGS and COMPILE-COMMANDS in a project's .narval/init.lisp
    reach clangd: a file's command before its didOpen, then those of the
    project's other sources, and again when the settings or the database
    change. Without either setting nothing is sent."""
    with Narval(binary, repo, rows=30, cols=140, timeout=120) as ed:
        os.makedirs(ed.path('bin'))
        with open(ed.path('bin/clangd'), 'w') as f:
            f.write('#!/bin/sh\nexec python3 "%s"\n'
                    % os.path.join(ed.repo, 'tools', 'fake_lsp_server.py'))
        os.chmod(ed.path('bin/clangd'), 0o755)
        log = ed.path('messages')
        ed.extra_env = {'PATH': ed.path('bin') + ':' + os.environ.get('PATH', ''),
                        'FAKE_LSP_MESSAGES': log}
        root = os.path.realpath(ed.path('proj'))
        os.makedirs(ed.path('proj/.git'))

        def messages():
            if not os.path.exists(log):
                return []
            with open(log) as f:
                return [json.loads(line) for line in f if line.endswith('\n')]

        def commands():
            """The last command sent for each file, by name."""
            last = {}
            for m in messages():
                if m['method'] == 'workspace/didChangeConfiguration':
                    changes = m['params']['settings']['compilationDatabaseChanges']
                    last.update((os.path.relpath(k, root), v) for k, v in changes.items())
            return last

        def argv(name):
            return commands().get(name, {}).get('compilationCommand')

        flags_project(ed, '')
        trust_and_open(ed, 'proj/src/a.c', 'helper(FOO)')
        wait_until(ed, lambda: any(m['method'] == 'textDocument/didOpen' for m in messages()),
                   'didOpen')
        ed.pump(1.5)
        assert commands() == {}, commands()

        # Set while clangd runs: the open file, and the one never opened.
        project_config(ed, '(define COMPILE-FLAGS "-Iinc \'-DFOO=1 + 1\'")\n')
        flags = ['clang', '-I' + root + '/inc', '-DFOO=1 + 1']
        wait_until(ed, lambda: argv('src/a.c') == flags + [root + '/src/a.c'], 'the flags of a.c')
        wait_until(ed, lambda: argv('src/b.c') == flags + [root + '/src/b.c'], 'the flags of b.c')
        assert commands()['src/a.c']['workingDirectory'] == root, commands()

        # A header gets one when it's opened, before the didOpen.
        open_file(ed, 'proj/inc/foo.h', 'int helper(int x);')
        wait_until(ed, lambda: argv('inc/foo.h'), 'the flags of foo.h')
        assert argv('inc/foo.h') == flags + ['-xc-header', root + '/inc/foo.h'], argv('inc/foo.h')
        order = [m['method'] for m in messages() if 'inc/foo.h' in json.dumps(m)]
        assert order.index('workspace/didChangeConfiguration') \
            < order.index('textDocument/didOpen'), order

        # A database somewhere clangd doesn't look, and a list of flags.
        database = ed.path('proj/out/debug/compile_commands.json')

        def write_database(define):
            with open(database, 'w') as f:
                json.dump([{'directory': root + '/out/debug', 'file': '../../src/a.c',
                            'command': 'cc -I../../inc %s -c ../../src/a.c' % define}], f)

        project_config(ed, '(define COMPILE-COMMANDS "out/debug")\n')
        ed.wait_for('COMPILE-COMMANDS: no ')
        os.makedirs(os.path.dirname(database))
        write_database('-DONE')
        wait_until(ed, lambda: argv('src/a.c') ==
                   ['cc', '-I../../inc', '-DONE', '-c', root + '/src/a.c'], 'the database')
        write_database('-DANOTHER')  # as a new configure run would
        wait_until(ed, lambda: '-DANOTHER' in argv('src/a.c'), 'the new database')
        # Half written, then gone: what was read before stands.
        before = len(messages())
        with open(database, 'w') as f:
            f.write('[{"directory": ')
        ed.pump(1.5)
        os.remove(database)
        ed.pump(1.5)
        assert len(messages()) == before, messages()[before:]
        write_database('-DANOTHER')
        project_config(ed, '(define COMPILE-COMMANDS "out/debug")\n'
                           '(define COMPILE-FLAGS (list "-DTWO WORDS"))\n')
        wait_until(ed, lambda: argv('src/a.c') ==
                   ['cc', '-I../../inc', '-DANOTHER', '-c', '-DTWO WORDS', root + '/src/a.c'],
                   'both settings')
        project_config(ed, '(define COMPILE-FLAGS 12)\n')
        ed.wait_for('COMPILE-FLAGS must be a string or a list of strings')
        ed.quit()


def compile_flags_cross(binary, repo):
    """A CMake build for another machine, set up by the stm32 package:
    CTRL-x E c adds COMPILE-COMMANDS to the project's config, and once it is
    loaded clangd gets the database's commands with the cross compiler's own
    include directories, asked from it once for each set of machine flags."""
    with Narval(binary, repo, rows=30, cols=140, timeout=120) as ed:
        os.makedirs(ed.path('bin'))
        os.makedirs(ed.path('newlib/include'))
        for name, script in (
                ('clangd', 'exec python3 "%s"' % os.path.join(ed.repo, 'tools', 'fake_lsp_server.py')),
                ('arm-none-eabi-gcc', 'echo "$*" >> "%s"\necho " %s" >&2'
                 % (ed.path('asked'), ed.path('newlib/include')))):
            with open(ed.path('bin/' + name), 'w') as f:
                f.write('#!/bin/sh\n%s\n' % script)
            os.chmod(ed.path('bin/' + name), 0o755)
        log = ed.path('messages')
        ed.extra_env = {'PATH': ed.path('bin') + ':' + os.environ.get('PATH', ''),
                        'FAKE_LSP_MESSAGES': log}
        flags_project(ed, '')
        root = os.path.realpath(ed.path('proj'))
        build = root + '/build/Debug'
        os.makedirs(build)
        with open(ed.path('proj/CMakeLists.txt'), 'w') as f:
            f.write('project(fw C)\n')
        with open(ed.path('proj/CMakePresets.json'), 'w') as f:  # as CubeMX writes
            f.write('{}\n')
        with open(build + '/compile_commands.json', 'w') as f:
            json.dump([{'directory': build, 'file': root + '/src/' + name,
                        'command': 'arm-none-eabi-gcc -mthumb -I../../inc -fcyclomatic-complexity'
                                   ' -c %s/src/%s' % (root, name)} for name in ('a.c', 'b.c')], f)
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(add-package "stm32")\n')
        trust_and_open(ed, 'proj/src/a.c', 'helper(FOO)')
        ed.keys(CTRL_X, 'E', 'c', delay=0.4)
        ed.wait_for('COMPILE-COMMANDS added to .narval/init.lisp')
        with open(ed.path('proj/.narval/init.lisp')) as f:
            assert '(define COMPILE-COMMANDS "build/Debug")' in f.read()
        assert not os.path.exists(ed.path('proj/.clangd'))
        ed.keys(CTRL_X, 'p', 't', delay=0.5)

        def sent():
            last = {}
            if os.path.exists(log):
                with open(log) as f:
                    for line in f:
                        if line.endswith('\n') and 'compilationDatabaseChanges' in line:
                            last.update(json.loads(line)['params']['settings']['compilationDatabaseChanges'])
            return last
        wait_until(ed, lambda: len(sent()) == 2, 'the commands')
        assert sent()[root + '/src/b.c']['compilationCommand'] == [
            'arm-none-eabi-gcc', '-mthumb', '-I../../inc', '-c',
            '-isystem' + ed.path('newlib/include'), root + '/src/b.c'], sent()
        with open(ed.path('asked')) as f:
            assert f.read() == '-mthumb -xc -E -v -\n'
        ed.keys(CTRL_X, 'E', 'c', delay=0.4)
        ed.wait_for('COMPILE-COMMANDS is set in .narval/init.lisp already')
        ed.quit()


def compile_flags_clangd(binary, repo):
    """The real clangd: COMPILE-FLAGS makes the include and the macro known,
    go-to-definition reaches a file never opened, and taking the flags away
    brings the errors back, with no file written in the project."""
    if not shutil.which('clangd'):
        raise Skip('no clangd')
    with Narval(binary, repo, rows=30, cols=140, timeout=120) as ed:
        flags_project(ed, '(define COMPILE-FLAGS "-Iinc")\n')
        trust_and_open(ed, 'proj/src/a.c', 'int main(void)')
        ed.wait_for("identifier 'FOO'", seconds=20)
        assert not any('file not found' in line for line in ed.text()), ed.text()
        project_config(ed, '(define COMPILE-FLAGS "-Iinc -DFOO=1")\n')
        wait_until(ed, lambda: not any("identifier 'FOO'" in line for line in ed.text()),
                   'the error going away')
        # On helper( of the second line.
        ed.keys(DOWN, *['\x1b[C'] * 26, delay=0.05)

        def jumped():
            ed.keys(CTRL_X, 'p', 'd', delay=1)
            return any('int helper(int x) { return x; }' in line for line in ed.text())
        wait_until(ed, jumped, 'the jump to b.c')
        found = sorted(os.path.relpath(os.path.join(d, f), ed.path('proj'))
                       for d, _, names in os.walk(ed.path('proj')) for f in names)
        assert found == ['.narval/init.lisp', 'inc/foo.h', 'notes.txt', 'src/a.c', 'src/b.c'], found
        ed.quit()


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


def dashboard_git_after_switch(binary, repo):
    """On the dashboard of a project reached with project-switch, from a
    working directory outside it: CTRL-x g, and ENTER on the git section's
    title and on its rows without a file of their own, open that project's
    *git* page; a changed file's row still opens the file."""
    if not git_available():
        raise Skip('git not found')

    def project(ed):
        proj = ed.path('proj')
        os.makedirs(proj)
        git('-C', proj, 'init', '-q')
        with open(ed.path('proj/gone.c'), 'w') as f:
            f.write('int gone;\n')
        with open(ed.path('proj/kept.c'), 'w') as f:
            f.write('int kept;\n')
        git('-C', proj, 'add', '.')
        git('-C', proj, '-c', 'user.email=t@example.org', '-c', 'user.name=t',
            'commit', '-qm', 'init')
        os.remove(ed.path('proj/gone.c'))  # " D", listed first
        with open(ed.path('proj/kept.c'), 'a') as f:
            f.write('int changed;\n')
        for i in range(8):  # past dashboard-git-count: "… 2 more"
            with open(ed.path('proj/new%d.c' % i), 'w') as f:
                f.write('int x;\n')
        with open(ed.path('.narval/projects'), 'w') as f:
            f.write('+ %s\n' % proj)

    def switch(ed):
        project(ed)
        ed.start()
        ed.keys(CTRL_X, 'p', 'p', delay=0.5)
        ed.wait_for('proj')
        ed.keys('\r', delay=0.5)
        ed.wait_for('▸ Git')

    def row(ed, needle):  # the screen row, which is the buffer's too here
        return next(i for i, line in enumerate(ed.text()) if needle in line)

    def move_to(ed, needle):
        ed.keys('\t', delay=0.3)  # "Branch", the row under "▸ Git"
        step = row(ed, needle) - row(ed, 'Branch    ')
        ed.keys(*['n' if step > 0 else 'p'] * abs(step), delay=0.1)

    def git_page(ed):
        ed.wait_for('Repo:')
        assert any('Repo:' in line and line.endswith('/proj')
                   for line in ed.text()), ed.text()

    with Narval(binary, repo, rows=40, cols=120) as ed:
        switch(ed)
        ed.keys(CTRL_X, 'g', delay=0.5)
        git_page(ed)
        ed.quit()
    for needle in ('▸ Git', 'Branch    ', 'Changes   ', 'D  gone.c', '2 more',
                   'Open git status'):
        with Narval(binary, repo, rows=40, cols=120) as ed:
            switch(ed)
            move_to(ed, needle)
            ed.keys('\r', delay=0.5)
            git_page(ed)
            ed.quit()
    with Narval(binary, repo, rows=40, cols=120) as ed:
        switch(ed)
        move_to(ed, 'M  kept.c')
        ed.keys('\r', delay=0.5)
        ed.wait_for('int changed;')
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
        # A refresh (r) and a new sort order (s) leave the cursor on its row.
        ed.keys(DOWN, DOWN, DOWN, delay=0.5)
        ed.wait_for('Ln 4/')
        ed.keys('r', delay=0.5)
        ed.wait_for('Ln 4/')
        ed.keys('s', delay=0.5)
        ed.wait_for('Ln 4/')
        ed.keys('s', 's', UP, UP, UP, delay=0.5)  # the first order again
        ed.wait_for('Ln 1/')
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

HIGHLIGHT_TEXT = ('\u00e9\U0001F600 foo bar baz\n'
                  'foo = old_name(baz)\n'
                  'total = foo + 1\n')
# The theme the lsp_highlight tests look for: function, parameter and the two
# highlight backgrounds, as pyte reports a truecolour cell.
HL_FUNCTION, HL_PARAMETER = 'c80a0a', '0ac80a'
HL_READ, HL_WRITE = '0a0ac8', 'c8c80a'


def highlight_editor(ed, mode, ext, env=None, text=HIGHLIGHT_TEXT):
    """Starts narval on a file of a made-up language, served by
    tools/fake_highlight_ls.py: `mode` is the position encoding it uses."""
    ed.extra_env = dict(env or {}, FAKE_LS_LOG=ed.path('ls.log'))
    with open(ed.path('a.' + ext), 'w') as f:
        f.write(text)
    with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
        f.write('\n(editor-set-theme-color "function" 200 10 10)\n'
                '(editor-set-theme-color "parameter" 10 200 10)\n'
                '(editor-set-theme-color "highlight-background" 10 10 200)\n'
                '(editor-set-theme-color "highlight-write-background" 200 200 10)\n'
                '(lsp-server "%s" "%s" "python3" "%s" "%s")\n'
                % (ext, ext, os.path.join(ed.repo, 'tools', 'fake_highlight_ls.py'), mode))
    ed.start('a.' + ext)
    ed.wait_for('Start the python3 language server for this project? (y/n)')
    ed.write('y\r')
    ed.wait_for('Project root:')  # the directory the server works in: as it is
    ed.write('\r')


def screen_row(ed, y):
    """The cells of a screen row that hold a character: [(x, cell)] (a wide
    character leaves an empty cell after it)."""
    row = ed.screen.buffer[y]
    return [(x, row[x]) for x in range(ed.cols) if row[x].data != '']


def find_word(ed, word):
    """Every place `word` is on screen: [(y, [x of each of its characters])]."""
    found = []
    for y in range(ed.rows):
        cells = screen_row(ed, y)
        text = ''.join(cell.data for _, cell in cells)
        start = text.find(word)
        while start >= 0:
            found.append((y, [cells[start + i][0] for i in range(len(word))]))
            start = text.find(word, start + 1)
    return found


def word_cells(ed, word):
    """The cells of each use of `word` on screen."""
    return [[ed.screen.buffer[y][x] for x in xs] for y, xs in find_word(ed, word)]


def wait_cells(ed, check, what, seconds=10):
    end = time.time() + seconds * pty_harness.TIME_SCALE
    ed.waiting = what
    while time.time() < end:
        try:
            if check():
                ed.waiting = None
                return
        except (IndexError, KeyError):
            pass
        ed.pump(0.1)
    raise AssertionError('%s never happened; the screen:\n%s' % (what, '\n'.join(ed.text())))


def coloured(cells, fg=None, bg=None):
    return all((fg is None or c.fg == fg) and (bg is None or c.bg == bg) for c in cells)


def tokens_drawn(ed):
    first = word_cells(ed, 'foo')
    return bool(first) and coloured(first[0], fg=HL_FUNCTION)


def check_tokens(ed):
    """What the server's tokens must look like on screen."""
    foos = word_cells(ed, 'foo')
    assert len(foos) == 3, ed.text()
    for cells in foos:
        assert coloured(cells, fg=HL_FUNCTION), [c.fg for c in cells]
    bazs = word_cells(ed, 'baz')
    assert len(bazs) == 2, ed.text()
    for cells in bazs:
        assert coloured(cells, fg=HL_PARAMETER), [c.fg for c in cells]
    old = word_cells(ed, 'old_name')[0]
    assert coloured(old, fg=HL_FUNCTION), [c.fg for c in old]
    # Deprecated: struck through, and only the name.
    assert all(c.strikethrough for c in old), 'old_name is not struck through'
    assert not any(c.strikethrough for c in word_cells(ed, 'total')[0])
    # A variable is not drawn in either colour; neither is the text between.
    for cells in word_cells(ed, 'bar') + word_cells(ed, 'total'):
        assert not any(c.fg in (HL_FUNCTION, HL_PARAMETER) for c in cells), [c.fg for c in cells]
    # Only the names: the blank after "foo" in the first row is not coloured.
    y, xs = find_word(ed, 'foo')[0]
    after = ed.screen.buffer[y][xs[-1] + 1]
    assert after.fg not in (HL_FUNCTION, HL_PARAMETER) and not after.strikethrough, after


def check_only_tokens_coloured(ed):
    """Whatever has a token's colour on screen is a name the server colours."""
    for y in range(ed.rows):
        cells = screen_row(ed, y)
        text = ''.join(c.data for _, c in cells)
        for i, (_, cell) in enumerate(cells):
            if cell.fg not in (HL_FUNCTION, HL_PARAMETER) or cell.data == ' ':
                continue
            m = None
            for w in re.finditer(r'[A-Za-z_]+', text):
                if w.start() <= i < w.end():
                    m = w.group(0)
            assert m in ('foo', 'old_name', 'baz'), \
                'cell %d,%d (%r) is coloured but is part of %r:\n%s' % (y, i, cell.data, m, ed.text())


def lsp_positions_session(binary, repo, encoding, env=None):
    """Rename, go to definition and formatting on lines where a character
    index, a UTF-8 byte and a UTF-16 code unit are all different numbers."""
    source = ('été 😀 aa, bb\n'
              '"éééé😀" fmt_me (aa, bb)\n')
    with Narval(binary, repo, rows=20, cols=80,
                env=dict(env or {}, FAKE_LSP_POSITIONS=encoding)) as ed:
        with open(ed.path('p.zz'), 'w', encoding='utf-8') as f:
            f.write(source)
        start_fake_lsp(ed)
        ed.start('p.zz')
        answer_fake_lsp_start(ed)

        # The second "bb", renamed: both uses of it, and only those.
        line = source.split('\n')[1]
        ed.keys('\x1b[B', *(['\x1b[C'] * line.index('bb')), delay=0.05)
        ed.keys('\x18', 'p', 'r')
        ed.wait_for('New name')
        ed.write('\x7f\x7fccc\r')
        ed.wait_for('Renamed')

        # From the "aa" of the second line to the first use of it.
        # (The rename leaves the cursor on the first line.)
        ed.keys('\x01', '\x1b[B', '\x01', *(['\x1b[C'] * line.index('aa')), delay=0.05)
        ed.keys('\x18', 'p', 'd')
        ed.wait_for('Ln 1/2, Col %d' % (source.index('aa') + 1))
        ed.keys('X')

        ed.keys('\x18', 'p', 'z')
        ed.wait_for('done')
        ed.keys('\x18', '\x13')
        ed.wait_for('File saved')
        with open(ed.path('p.zz'), encoding='utf-8') as f:
            saved = f.read()
        assert saved == ('été 😀 Xaa, ccc\n'
                         '"éééé😀" done (aa, ccc)\n'), repr(saved)
        ed.quit()


def lsp_positions_utf8(binary, repo):
    """Columns in UTF-8 bytes (rust-analyzer): edits and jumps land on the
    character the server meant, not on the one with that index."""
    lsp_positions_session(binary, repo, 'utf-8')


def lsp_positions_utf16(binary, repo):
    """The same with the protocol's default, UTF-16 code units, where a
    character outside the BMP counts twice. The formatter replaces the whole
    document, up to the line after the last: the last line stays single."""
    lsp_positions_session(binary, repo, 'utf-16', env={'FAKE_LSP_WHOLE_FORMAT': '1'})


def lsp_highlight_session(binary, repo, mode, ext, env=None):
    with Narval(binary, repo, rows=14, cols=60) as ed:
        highlight_editor(ed, mode, ext, env)
        wait_cells(ed, lambda: tokens_drawn(ed), 'the tokens on screen')
        ed.pump(0.5)
        check_tokens(ed)

        # The inlay hint is in front of "baz" and is neither of the colours.
        assert any('old_name(n:baz)' in line for line in ed.text()), ed.text()
        hint = word_cells(ed, 'n:baz')[0]
        assert coloured(hint[:2], fg=None) and not any(c.fg == HL_PARAMETER for c in hint[:2]), \
            [c.fg for c in hint]
        assert coloured(hint[2:], fg=HL_PARAMETER), [c.fg for c in hint]
        # The padding after a row is the row's own background: the cursor
        # line's, here, the same as its blanks.
        y, xs = find_word(ed, 'foo')[0]
        blank = ed.screen.buffer[y][xs[-1] + 1].bg
        assert ed.screen.buffer[y][ed.cols - 1].bg == blank

        # Onto "foo": its other uses are highlighted once the cursor has rested
        # (writes in the other colour), and nothing else.
        ed.keys('\x1b[C', '\x1b[C', '\x1b[C', delay=0.1)
        wait_cells(ed, lambda: coloured(word_cells(ed, 'foo')[1], bg=HL_WRITE), 'the highlights')
        foos = word_cells(ed, 'foo')
        assert coloured(foos[0], bg=HL_READ) and coloured(foos[2], bg=HL_READ), \
            [[c.bg for c in cells] for cells in foos]
        for word in ('bar', 'total', 'old_name'):
            for cells in word_cells(ed, word):
                assert not any(c.bg in (HL_READ, HL_WRITE) for c in cells), word
        # Still the token's colour on top of the background, and the row's
        # own background after.
        assert coloured(foos[0], fg=HL_FUNCTION)
        y, xs = find_word(ed, 'foo')[0]
        assert ed.screen.buffer[y][xs[-1] + 1].bg not in (HL_READ, HL_WRITE)
        # What was asked: the cursor's position in the server's own units.
        column = 7 if mode == 'utf8' else 4
        with open(ed.path('ls.log')) as f:
            log = f.read()
        assert 'documentHighlight 0:%d' % column in log, log
        asked = log.count('documentHighlight')

        # Along the word, and to another use of it: the set stays, nothing is
        # asked again.
        ed.keys('\x1b[C', delay=0.6)
        assert coloured(word_cells(ed, 'foo')[1], bg=HL_WRITE)
        with open(ed.path('ls.log')) as f:
            assert f.read().count('documentHighlight') == asked
        # Off a word: gone.
        ed.keys('\x1b[B', '\x1b[B', '\x1b[H', *(['\x1b[C'] * 6), delay=0.1)
        wait_cells(ed, lambda: not any(c.bg in (HL_READ, HL_WRITE)
                                       for y in range(ed.rows) for _, c in screen_row(ed, y)),
                   'the highlights gone')
        ed.quit()


def lsp_highlight_utf8(binary, repo):
    """Semantic tokens and the other uses of the word under the cursor, drawn
    from a server that counts columns in UTF-8 bytes (after an accent and an
    emoji), in a file the syntax highlighter has no language for."""
    lsp_highlight_session(binary, repo, 'utf8', 'zz')


def lsp_highlight_utf16(binary, repo):
    """The same from a server on the protocol's default, UTF-16 code units,
    which fails its first tokens request (ContentModified): the editor asks
    again. In a file the syntax highlighter colours."""
    lsp_highlight_session(binary, repo, 'utf16', 'lisp', env={'FAKE_LS_FAIL_ONCE': '1'})


def lsp_highlight_range(binary, repo):
    """A server that only answers for a range of rows (as one that can't do
    a whole file does) is asked for the rows around the view, and again
    once the view leaves them."""
    with Narval(binary, repo, rows=14, cols=60) as ed:
        highlight_editor(ed, 'utf8', 'zz', {'FAKE_LS_RANGE_ONLY': '1'},
                         text=''.join('foo %d\n' % n for n in range(400)))
        wait_cells(ed, lambda: tokens_drawn(ed), 'the first rows coloured')
        with open(ed.path('ls.log')) as f:
            ranges = re.findall(r'range (\d+)-(\d+)', f.read())
        assert ranges and ranges[0][0] == '0' and 12 <= int(ranges[0][1]) < 100, ranges
        # Far below what was asked for: the cursor goes there, the view follows.
        ed.write('\x1b[B' * 250)
        wait_cells(ed, lambda: bool(word_cells(ed, 'foo 250')) and all(
            coloured(cells[:3], fg=HL_FUNCTION) for cells in word_cells(ed, 'foo 2')),
            'the rows after the scroll coloured')
        with open(ed.path('ls.log')) as f:
            ranges = re.findall(r'range (\d+)-(\d+)', f.read())
        assert int(ranges[-1][0]) > 100, ranges
        ed.quit()


def lsp_highlight_refresh(binary, repo):
    """workspace/semanticTokens/refresh, sent while a tokens request is
    being answered: that answer is not the latest, so the editor asks
    again, and what the server now says shows with no edit."""
    with Narval(binary, repo, rows=14, cols=60) as ed:
        highlight_editor(ed, 'utf8', 'zz', {'FAKE_LS_REFRESH': '1'})
        wait_cells(ed, lambda: tokens_drawn(ed), 'the tokens on screen')
        wait_cells(ed, lambda: coloured(word_cells(ed, 'bar')[0], fg=HL_FUNCTION),
                   '"bar" a function after the refresh')
        with open(ed.path('ls.log')) as f:
            assert f.read().count('semanticTokens') >= 2
        ed.quit()


def lsp_highlight_edit(binary, repo):
    """An edit while the server is answering: the old answer is for text
    that is gone, so it is thrown away rather than drawn on the wrong
    words, and once the new one is in, it is right. After an edit the tokens
    already drawn move with their words."""
    with Narval(binary, repo, rows=14, cols=60) as ed:
        highlight_editor(ed, 'utf8', 'zz', {'FAKE_LS_DELAY_AFTER': '0', 'FAKE_LS_DELAY_MS': '1500'})
        # Typed while the first answer is on its way.
        ed.keys('x', 'y', delay=0.1)
        end = time.time() + 6 * pty_harness.TIME_SCALE
        while time.time() < end and not tokens_drawn(ed):
            check_only_tokens_coloured(ed)
            ed.pump(0.1)
        assert tokens_drawn(ed), ed.text()
        assert any('xy\u00e9\U0001F600 foo bar baz' in line for line in ed.text()), ed.text()
        # Typing before a drawn name: it keeps its colour, and the new
        # letters are not given one, before the server has said anything.
        ed.keys('z', delay=0.15)
        assert any('xyz\u00e9\U0001F600 foo bar baz' in line for line in ed.text()), ed.text()
        check_only_tokens_coloured(ed)
        assert coloured(word_cells(ed, 'foo')[0], fg=HL_FUNCTION), ed.text()
        ed.pump(2.5)
        check_tokens(ed)


def session_project(ed, name, files):
    """A project (a .git directory marks it) of 60-line files."""
    os.makedirs(ed.path(name + '/.git'))
    for file in files:
        with open(ed.path('%s/%s' % (name, file)), 'w') as f:
            f.write(''.join('%s %d\n' % (file[0], i) for i in range(1, 61)))


def session_open(ed, file, shows):
    """Opens a file of the current project from the open-file prompt."""
    ed.keys(CTRL_X, 'f', delay=0.4)
    ed.wait_for('Open :')
    ed.write(file)
    ed.pump(0.3)
    ed.keys('\r', delay=0.4)
    ed.wait_for(shows)


def session_files(ed):
    """{project name: its session file's text}."""
    folder = ed.path('.narval/sessions')
    found = {}
    for name in os.listdir(folder) if os.path.isdir(folder) else []:
        with open(os.path.join(folder, name)) as f:
            found[name.rsplit('-', 1)[0]] = f.read()
    return found


def session_restart(ed, *args, **kwargs):
    ed.status = None
    os.close(ed.fd)
    ed.screen.reset()
    ed.start(*args, **kwargs)


def session_restore(binary, repo):
    """Quitting and starting again in the project brings back both panes,
    each on its file with its cursor. `narval file` and quitting right away
    leave the session alone; a deleted file's pane is closed. SESSION-RESTORE
    is off by default: the test turns it on."""
    with Narval(binary, repo, rows=30, cols=120, timeout=120) as ed:
        session_project(ed, 'proj', ['alpha.txt', 'beta.txt'])
        # What is typed below is dropped: no copy to offer to recover.
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define AUTOSAVE-INTERVAL 0)\n'
                    '(define SESSION-RESTORE #t)\n')
        ed.start(cwd='proj')
        assert not session_files(ed)
        session_open(ed, 'alpha.txt', 'a 1')
        ed.keys(*([DOWN] * 45), delay=0.03)
        ed.keys(CTRL_X, '"', delay=0.4)
        session_open(ed, 'beta.txt', 'b 1')
        ed.keys(*([DOWN] * 4), delay=0.05)
        ed.quit()
        saved = session_files(ed)['proj']
        assert saved.count('\nfile ') == 2 and saved.count('\npane ') == 2, saved

        session_restart(ed, cwd='proj')
        ed.wait_for('Session restored: 2 files')
        ed.wait_for('b 5')
        ed.wait_for('a 46')
        ed.keys('X', delay=0.3)              # beta.txt has focus, on line 5
        ed.wait_for('Xb 5')
        ed.keys(CTRL_X, 'o', delay=0.3)
        ed.keys('Y', delay=0.3)              # and alpha.txt is on line 46
        ed.wait_for('Ya 46')
        ed.keys(CTRL_X, 'u', delay=0.3)
        ed.keys(CTRL_X, 'o', delay=0.3)
        ed.keys(CTRL_X, 'u', delay=0.3)
        ed.quit()
        saved = session_files(ed)['proj']

        session_restart(ed, 'proj/alpha.txt')
        ed.wait_for('a 1')
        assert not any('b 5' in line for line in ed.text()), ed.text()
        ed.quit()
        assert session_files(ed)['proj'] == saved

        os.remove(ed.path('proj/beta.txt'))
        ed.cols = 90
        ed.screen.resize(30, 90)
        session_restart(ed, cwd='proj')
        ed.wait_for('Session restored: 1 file')
        ed.wait_for('a 46')
        assert not any('│' in line[30:60] for line in ed.text()[:20]), ed.text()
        ed.quit()


def session_switch(binary, repo):
    """With SESSION-RESTORE on, project-switch reopens the other project's
    session, and saves the one it leaves; #f, the default, starts on the
    dashboard."""
    with Narval(binary, repo, rows=30, cols=120, timeout=120) as ed:
        session_project(ed, 'one', ['alpha.txt'])
        session_project(ed, 'two', ['beta.txt'])
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define SESSION-RESTORE #t)\n')
        ed.start(cwd='one')
        session_open(ed, 'alpha.txt', 'a 1')
        ed.quit()
        session_restart(ed, cwd='two')
        session_open(ed, 'beta.txt', 'b 1')
        ed.keys(*([DOWN] * 2), delay=0.05)
        ed.keys(CTRL_X, 'p', 'p', delay=0.5)
        ed.keys('one', delay=0.3)
        ed.keys('\r', delay=0.5)
        ed.wait_for('Session restored: 1 file')
        ed.wait_for('a 1')
        saved = session_files(ed)
        assert 'file 2 0 ' in saved['two'] and 'beta' not in saved['one'], saved
        ed.quit()

        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define SESSION-RESTORE #f)\n')
        session_restart(ed, cwd='one')
        ed.wait_for('◆ one')
        ed.quit()


# The command prompt comes filled in with the last command: backspace it away.
def compile_command(ed, command):
    """CTRL-x C c, the filled-in command backspaced away, then `command`."""
    ed.keys(CTRL_X, 'C', 'c', delay=0.5)
    ed.keys(*(['\x7f'] * 60), delay=0.01)
    ed.keys(command, '\r', delay=0.3)


COMPILE_MAKE = 'all:\n\tcc -Wall -c src/main.c -o main.o\n\tcc -Wall -c src/util.c -o util.o\n'
COMPILE_MAIN = '#include <stdio.h>\nint main(void) {\n\tint x = ;\n\treturn x + y;\n}\n'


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
        # The next error, with its message in the status line. Not its number:
        # gcc's notes, which n skips, count in it, and clang prints none here.
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('] src/main.c:3:')
        assert compile_status(ed)[0] == 3, ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('] src/main.c:4:')
        assert compile_status(ed)[0] == 4, ed.text()
        # util.c is not open: loading it must not move what was recorded.
        ed.keys(CTRL_X, 'n', delay=0.6)
        ed.wait_for('] src/util.c:2:')
        assert compile_status(ed)[0] == 2, ed.text()
        assert 'util.c' in ''.join(ed.text()[-4:]), ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('] src/util.c:5:')
        assert compile_status(ed)[0] == 5, ed.text()
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('(wrapped) src/main.c:3:')
        assert compile_status(ed)[0] == 3, ed.text()
        assert 'main.c' in ''.join(ed.text()[-4:]), ed.text()
        ed.keys(CTRL_X, 'N', delay=0.4)
        ed.wait_for('(wrapped) src/util.c:5:')
        # Two lines in front of main.c's errors: they follow.
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('(wrapped) src/main.c:3:')
        ed.keys(*([UP] * 6), '\x01', '\r', '\r', delay=0.3)  # top of the file, two new lines
        ed.keys(CTRL_X, 'n', delay=0.4)
        ed.wait_for('] src/main.c:4:')
        assert compile_status(ed)[0] == 6, ed.text()
        ed.keys(CTRL_X, 'N', delay=0.4)
        ed.wait_for('] src/main.c:3:')
        assert compile_status(ed)[0] == 5, ed.text()
        # CTRL-x C b goes into the output: n there keeps the focus, ENTER
        # opens the file.
        ed.keys(CTRL_X, 'C', 'b', delay=0.4)
        assert '*compilation*' in next(r for r in ed.text() if ' Ln ' in r), ed.text()
        ed.keys('n', delay=0.4)
        ed.wait_for('] src/main.c:4:')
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


def git_available():
    return shutil.which('git') is not None


def git(*args):
    subprocess.run(['git'] + list(args), check=True, stdin=subprocess.DEVNULL,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def word_completion(binary, repo):
    """No language server: typing the start of a word known to the project
    (here only in another file, which nobody has opened) offers it. The
    popup waits to be asked: ENTER stays a newline, CTRL-n then ENTER takes
    the word."""
    if not git_available():
        raise Skip('git is not installed')
    with Narval(binary, repo, cols=120) as ed:
        os.makedirs(ed.path('proj'))
        with open(ed.path('proj/other.c'), 'w') as f:
            f.write('int calculate_total_price(int n) { return n; }\n')
        with open(ed.path('proj/main.c'), 'w') as f:
            f.write('')
        git('-C', ed.path('proj'), 'init', '-q')
        ed.start('proj/main.c')
        # The project is read a few milliseconds per tick: give it a moment.
        ed.pump(1.0)
        ed.write('calc')
        ed.wait_for('calculate_total_price', 8)
        assert any('word' in line and 'calculate_total_price' in line
                   for line in ed.text()), ed.text()
        ed.write('\r')  # nothing was picked: a newline, not the word
        ed.pump(0.5)
        text = ed.text()
        assert not any(line.lstrip().startswith('calculate_total_price') and 'word' not in line
                       for line in text), text
        assert any(line.rstrip().endswith('calc') for line in text), text
        ed.write('calc')
        ed.wait_for('calculate_total_price', 8)
        ed.write('\x0e')  # CTRL-n: pick the first
        ed.pump(0.3)
        ed.write('\r')
        ed.pump(0.5)
        text = [line for line in ed.text() if 'calculate_total_price' in line]
        assert len(text) == 1 and text[0].lstrip().endswith('calculate_total_price') \
            or any(line.rstrip().endswith('calculate_total_price') for line in text), text
        ed.quit()


def project_search_background(binary, repo):
    """The search finds a file git doesn't track yet, ignores case when the
    pattern has no capital, matches whole words for CTRL-x S, and says so
    when it stops at its cap instead of passing the results off as all."""
    if not git_available():
        raise Skip('git is not installed')
    with Narval(binary, repo, cols=120) as ed:
        os.makedirs(ed.path('proj'))
        with open(ed.path('proj/main.c'), 'w') as f:
            f.write('len = 1;\nlength = 2;\n')
        git('-C', ed.path('proj'), 'init', '-q')
        git('-C', ed.path('proj'), 'add', 'main.c')
        with open(ed.path('proj/new.c'), 'w') as f:  # untracked
            f.write('int Needle_Unique = 3;\n')
        with open(ed.path('proj/many.txt'), 'w') as f:
            f.write('marker\n' * 6000)
        ed.start('proj/main.c')
        ed.keys(CTRL_X, 's', delay=0.4)
        ed.wait_for('Search project:')
        ed.write('needle_unique\r')
        ed.wait_for('1 match for "needle_unique" in 1 file', 10)
        assert any('new.c' in line for line in ed.text()), ed.text()
        ed.keys('\x1b', delay=0.2)
        ed.keys(CTRL_X, 's', delay=0.4)
        ed.wait_for('Search project:')
        ed.write('marker\r')
        ed.wait_for('(truncated)', 10)
        ed.quit()
    with Narval(binary, repo, cols=120) as ed:
        os.makedirs(ed.path('proj'))
        with open(ed.path('proj/main.c'), 'w') as f:
            f.write('len = 1;\nlength = 2;\n')
        git('-C', ed.path('proj'), 'init', '-q')
        ed.start('proj/main.c')
        ed.keys(CTRL_X, 'S', delay=0.4)  # the word under the cursor: len
        ed.wait_for('1 match for whole word "len"', 10)
        ed.quit()


def popup_rows(ed):
    """The completion popup's rows, without its frame."""
    return [line.split('│')[1].strip('▎ ') for line in ed.text() if line.count('│') >= 2]


def word_completion_project(ed):
    os.makedirs(ed.path('proj/.narval'))
    with open(ed.path('proj/b.zz'), 'w') as f:
        f.write('greeting_total\ncounter_total\n')
    with open(ed.path('proj/a.zz'), 'w') as f:
        f.write('\n')
    start_fake_lsp(ed)
    ed.start('proj/a.zz')
    answer_fake_lsp_start(ed)


def word_completion_with_server(binary, repo):
    """With a language server, its items come first and ENTER takes one; the
    project's words follow. Where it has nothing, the words are offered
    alone, and ENTER stays a newline."""
    with Narval(binary, repo, cols=100) as ed:
        word_completion_project(ed)
        ed.write('gree')
        ed.wait_for('greeting_total')
        rows = popup_rows(ed)
        assert len(rows) == 2 and 'greet ' in rows[0] + ' ' and 'greeting_total' in rows[1], rows
        ed.write('\r')
        ed.pump(0.5)
        assert any('greet(name, times)' in line for line in ed.text()), ed.text()
        ed.quit()
    with Narval(binary, repo, cols=100) as ed:
        word_completion_project(ed)
        ed.write('coun')
        ed.wait_for('counter_total')
        assert len(popup_rows(ed)) == 1, ed.text()
        ed.write('\rx')
        ed.pump(0.5)
        text = ed.text()
        assert text[0].endswith(' coun') and text[1].endswith(' x'), text
        ed.quit()


def word_completion_slow_server(binary, repo):
    """A server that takes its time: the words come first, its answer joins
    them, and doesn't replace a word already being picked."""
    with Narval(binary, repo, cols=100) as ed:
        ed.extra_env = {'FAKE_LSP_COMPLETION_DELAY_MS': '1500'}
        word_completion_project(ed)
        ed.write('gree')
        ed.wait_for('greeting_total', 5)
        assert len(popup_rows(ed)) == 1, ed.text()
        ed.pump(2.0)
        rows = popup_rows(ed)
        assert len(rows) == 2 and 'greeting_total' in rows[1], rows
        ed.keys('\x1b', delay=0.3)
        ed.write('t')
        ed.wait_for('greeting_total', 5)
        ed.write('\x0e')
        ed.pump(2.0)
        rows = popup_rows(ed)
        assert len(rows) == 1 and 'greeting_total' in rows[0], rows
        ed.write('\r')
        ed.pump(0.4)
        assert ed.text()[0].endswith(' greeting_total'), ed.text()
        ed.quit()


def project_search_while_working(binary, repo):
    """Results that come after the user went on typing don't take the pane;
    a second search replaces the first; quitting doesn't wait for one; and
    outside a repository the search is the same."""
    real_git = shutil.which('git')
    if not real_git:
        raise Skip('git is not installed')
    with Narval(binary, repo, cols=120) as ed:
        os.makedirs(ed.path('proj'))
        os.makedirs(ed.path('bin'))
        with open(ed.path('bin/git'), 'w') as f:
            f.write('#!/bin/sh\ncase " $* " in *" grep "*) sleep 2;; esac\nexec "%s" "$@"\n'
                    % real_git)
        os.chmod(ed.path('bin/git'), 0o755)
        ed.extra_env = {'PATH': ed.path('bin') + ':' + os.environ.get('PATH', '')}
        with open(ed.path('proj/main.c'), 'w') as f:
            f.write('first_needle\nsecond_needle\n')
        git('-C', ed.path('proj'), 'init', '-q')
        ed.start('proj/main.c')

        def search(what):
            ed.keys(CTRL_X, 's', delay=0.3)
            ed.wait_for('Search project:')
            ed.write(what + '\r')

        search('first_needle')
        ed.wait_for('Searching for')
        ed.write('zq ')
        ed.wait_for('see the *search* buffer', 10)
        assert any('zq first_needle' in line for line in ed.text()), ed.text()
        search('first_needle')
        ed.pump(0.3)
        search('second_needle')
        ed.wait_for('1 match for "second_needle"', 10)
        ed.pump(2.5)
        assert any('for "second_needle" in 1 file' in line for line in ed.text()), ed.text()
        search('first_needle')
        ed.pump(0.3)
        started = time.time()
        os.kill(ed.pid, 0)
        ed.write('\x18\x03')
        ed.pump(0.5)
        if any('(y/n)' in line for line in ed.text()):  # the warning isn't a question
            ed.write('y\r')
        ed.write('\x18\x03')
        ed.wait_exit(10)
        assert time.time() - started < 5
    with Narval(binary, repo, cols=120) as ed:
        os.makedirs(ed.path('proj/.narval'))
        os.makedirs(ed.path('proj/sub/deep'))
        with open(ed.path('proj/main.c'), 'w') as f:
            f.write('x\n')
        with open(ed.path('proj/sub/deep/other.c'), 'w') as f:
            f.write('int Needle_Unique;\n')
        ed.start('proj/main.c')
        ed.keys(CTRL_X, 's', delay=0.3)
        ed.wait_for('Search project:')
        ed.write('needle_unique\r')
        ed.wait_for('1 match for "needle_unique" in 1 file', 10)
        ed.quit()


FOLD_SAMPLE = """class A:
    def one(self):
        x = 1
        return x

    def two(self):
        y = 2
        return y

tail line
"""


def code_folding(binary, repo):
    """CTRL-x TAB folds the block under the cursor into its line ("... N
    lines"); the cursor keys, the line numbers and the mouse go past what it
    hides; a search into it opens the fold around the match; CTRL-x / a
    folds every block and CTRL-x / u opens them all; clicking the marker
    opens its fold. Works on a plain text file: no language is needed."""
    with Narval(binary, repo, rows=24, cols=100) as ed:
        with open(ed.path('fold.txt'), 'w') as f:
            f.write(FOLD_SAMPLE)
        ed.start('fold.txt')
        ed.wait_for('tail line')
        ed.keys(CTRL_X, '\t', delay=0.3)  # the cursor is on "class A:"
        ed.wait_for('7 lines')
        text = ed.text()
        assert not any('def one' in line for line in text), text
        assert 'class A:' in text[0] and '\u22ef 7 lines' in text[0], text[0]
        assert text[1].split() == ['9'], text[1]  # line 9 follows line 1
        assert text[2].split() == ['10', 'tail', 'line'], text[2]
        # Down goes to the line after the fold, and up comes back to its header.
        ed.keys(DOWN, delay=0.2)
        assert ed.screen.cursor.y == 1, ed.screen.cursor.y
        ed.keys(UP, delay=0.2)
        assert ed.screen.cursor.y == 0, ed.screen.cursor.y
        # The same key opens it.
        ed.keys(CTRL_X, '\t', delay=0.3)
        ed.wait_for('def one')
        assert not any('7 lines' in line for line in ed.text()), ed.text()
        # Fold everything, then look for a line inside the innermost block:
        # the folds around the match open, the other one stays folded.
        ed.keys(CTRL_X, '/', 'a', delay=0.3)
        ed.wait_for('7 lines')
        assert not any('def two' in line for line in ed.text()), ed.text()
        ed.keys('\x13', delay=0.2)  # CTRL-s
        ed.write('return y\r')
        ed.wait_for('return y')
        text = ed.text()
        assert any('def one' in line and '2 lines' in line for line in text), text
        assert any('def two' in line for line in text), text
        assert not any('return x' in line for line in text), text
        # Opening everything shows it all again.
        ed.keys(CTRL_X, '/', 'u', delay=0.3)
        ed.wait_for('return x')
        assert not any('lines' in line for line in ed.text()), ed.text()
        # A click on the marker opens the fold it belongs to.
        ed.keys(CTRL_X, 'a', delay=0.2)  # top of the buffer
        ed.keys(CTRL_X, '/', 'c', delay=0.3)
        ed.wait_for('7 lines')
        col = ed.text()[0].index('\u22ef') + 2
        ed.keys(*click(1, col), delay=0.3)
        ed.wait_for('def one')
        # A second pane whose cursor is inside a block folded from the first
        # one: going back to it leaves the fold closed.
        ed.keys(DOWN, DOWN, delay=0.1)
        ed.keys(CTRL_X, '"', delay=0.3)
        ed.keys(CTRL_X, 'a', delay=0.2)
        ed.keys(CTRL_X, '/', 'c', delay=0.3)
        ed.wait_for('7 lines')
        ed.keys(CTRL_X, 'o', delay=0.3)
        ed.pump(0.3)
        assert sum(line.count('7 lines') for line in ed.text()) == 2, ed.text()
        # ENTER at the end of a folded line opens it, the new line in view.
        ed.keys(CTRL_X, 'a', delay=0.2)
        ed.keys('\x05', '\r', 'N', 'E', 'W', delay=0.2)
        ed.wait_for('NEW')
        assert any('def one' in line for line in ed.text()), ed.text()
        for _ in range(4):
            ed.keys(CTRL_X, 'u', delay=0.1)
        ed.quit()


def edit_and_save(binary, repo, name, data, *keys):
    """The bytes of a file holding `data` after opening it, pressing `keys`
    and saving."""
    with Narval(binary, repo) as ed:
        with open(ed.path(name), 'wb') as f:
            f.write(data)
        ed.start(name)
        ed.keys(*keys)
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        with open(ed.path(name), 'rb') as f:
            out = f.read()
        ed.quit()
    return out


def save_keeps_bytes(binary, repo):
    """Saving writes back what the file held, whatever that is: tabs, NUL
    bytes, line endings, bytes that aren't UTF-8. Only the typed X is new."""
    files = {
        'Makefile': b'all:\n\techo hi\n\t\tdeep\tend\n',
        'crlf.txt': b'a\r\n\tb\r\n',
        'latin1.txt': b'caf\xe9\tx\n',
        'nul.bin': b'line1\nab\0cd\n\0\0\r\nline4\n',
        'nul-crlf.bin': b'a\0\r\nb\nc',  # keeps its \\r, gets no last newline
        'overlong.bin': b'a\xc0\x80b\0\n',  # how a NUL is held, in a file
    }
    for name, data in files.items():
        out = edit_and_save(binary, repo, name, data, 'X')
        assert out == b'X' + data, (name, out)


def tab_columns(binary, repo):
    """A tab is drawn up to its tab stop and is one character for the
    cursor: moving over it, deleting it, going up and down by columns,
    scrolling sideways, selecting."""
    with Narval(binary, repo, cols=60) as ed:
        with open(ed.path('t.txt'), 'w') as f:
            f.write('\tone\nab\ttwo\n0123456789\n\t' + 'w' * 80 + 'END\n')
        ed.start('t.txt')
        ed.wait_for('one')
        width = 2  # TAB-LENGTH in the default config
        rows = ed.text()
        left = rows[2].index('0123456789')
        assert rows[0][left:] == ' ' * width + 'one', rows[0]
        assert rows[1][left:] == 'ab' + ' ' * width + 'two', rows[1]
        ed.keys(RIGHT)  # over the tab, to the 'o'
        assert ed.screen.cursor.x == left + width, ed.screen.cursor.x
        ed.keys(DOWN, DOWN)  # the same column on a line without tabs
        assert ed.screen.cursor.x == left + width, ed.screen.cursor.x
        ed.keys('X')
        assert ed.text()[2][left:] == '01X23456789', ed.text()[2]
        ed.keys(DOWN, '\x05', delay=0.3)  # CTRL-e: the end of the long line
        assert any(line.endswith('END') for line in ed.text()), ed.text()
        ed.keys('\x01', delay=0.3)
        ed.keys(RIGHT, '\x7f', delay=0.3)  # BACKSPACE takes the whole tab
        assert ed.text()[3][left:].startswith('www'), ed.text()[3]
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        with open(ed.path('t.txt')) as f:
            assert f.read() == '\tone\nab\ttwo\n01X23456789\n' + 'w' * 80 + 'END\n'
        ed.quit()


def tab_indentation(binary, repo):
    """TAB and ENTER indent the way the file does: with tabs where it has
    them (or must, in a Makefile), with spaces elsewhere."""
    out = edit_and_save(binary, repo, 'a.c', b'{\n\tone;\n}\n', DOWN, '\x05', '\r', 'two;')
    assert out == b'{\n\tone;\n\ttwo;\n}\n', out
    out = edit_and_save(binary, repo, 'b.c', b'{\n\tone;\n}\n', DOWN, '\t')
    assert out == b'{\n\t\tone;\n}\n', out
    out = edit_and_save(binary, repo, 'c.c', b'{\n  one;\n}\n', DOWN, '\x05', '\r', '\t', 'two;')
    assert out == b'{\n  one;\n    two;\n}\n', out
    out = edit_and_save(binary, repo, 'Makefile', b'all:\n', '\x05', '\r', '\t', 'true')
    assert out == b'all:\n\ttrue\n', out


def smart_delimiters(binary, repo):
    """The smart_delimiters package: brackets and quotes close themselves,
    a closing quote is stepped over, and an apostrophe stays alone."""
    cases = [
        # typed, saved
        ('a(b', 'a(b)'),
        ('[b', '[b]'),
        ('{b', '{b}'),
        ('<b', '<b>'),
        # A closing key steps over the closing character already there.
        ('a(b)', 'a(b)'),
        ('[b]', '[b]'),
        ('{b}', '{b}'),
        ('<b>', '<b>'),
        ('f(g(x)) + [1]', 'f(g(x)) + [1]'),
        ('f(a[0], {1})', 'f(a[0], {1})'),
        ('a)]}>', 'a)]}>'),
        ('(a b) c)', '(a b) c)'),
        ("x = 'a' + 1", "x = 'a' + 1"),
        ('x = "a" + 1', 'x = "a" + 1'),
        ('""x', '""x'),
        ('f"', 'f""'),
        ('f"a"', 'f"a"'),
        ("it's", "it's"),
        ("\u00e9t\u00e9's", "\u00e9t\u00e9's"),
        ('"say \\"hi\\"" x', '"say \\"hi\\"" x'),
        ('"a\\\\" x', '"a\\\\" x'),
        ("don't 'quote' me", "don't 'quote' me"),
    ]
    for typed, saved in cases:
        with Narval(binary, repo) as ed:
            with open(ed.path('a.txt'), 'wb') as f:
                f.write(b'')
            ed.start('a.txt')
            ed.keys(*typed, delay=0.05)
            ed.wait_for(saved)
            assert 'is not an operator' not in '\n'.join(ed.text()), ed.text()
            ed.keys(CTRL_X, '\x13', delay=0.3)
            ed.wait_for('File saved')
            with open(ed.path('a.txt'), 'rb') as f:
                out = f.read().decode().rstrip('\n')
            ed.quit()
        assert out == saved, (typed, out)


def pasted(text):
    """`text` as a terminal sends a paste in bracketed paste mode."""
    return '\x1b[200~' + text + '\x1b[201~'


def bracketed_paste(binary, repo):
    """A paste goes in as it is, with no indentation or closing bracket
    added, and is undone in one step; typing goes on as before after it."""
    code = 'int f(void) {\n  if (x) {\n\tg("it\'s", \'[\', "\u00e9");\n  }\n}\n'
    # A terminal sends CR for a line break; CRLF comes from some clipboards.
    for name, newline in (('a.c', '\r'), ('b.c', '\r\n'), ('c.c', '\n')):
        out = edit_and_save(binary, repo, name, b'',
                            pasted(code[:-1].replace('\n', newline)))
        assert out == code.encode(), (newline, out)
    out = edit_and_save(binary, repo, 'd.c', b'', 'a', pasted('(\r  '), 'b(')
    assert out == b'a(\n  b()\n', out
    out = edit_and_save(binary, repo, 'e.c', b'kept\n', pasted(code), CTRL_X, 'u')
    assert out == b'kept\n', out
    out = edit_and_save(binary, repo, 'f.c', b'', pasted(''), 'x')
    assert out == b'x\n', out

    with Narval(binary, repo) as ed:
        for name in ('g.c', 'other.c'):
            with open(ed.path(name), 'wb') as f:
                f.write(b'')
        ed.start('g.c')
        ed.wait_for('g.c')
        assert b'\x1b[?2004h' in ed.output
        # Cut in two on the way (a slow connection), end marker included.
        for part in ('\x1b[200~if (a) {\r', '  b;\r}', '\x1b[20', '1~'):
            ed.write(part)
            ed.pump(0.4)
        # Recorded in a macro, a paste is still a paste when replayed.
        ed.keys(CTRL_X, '(', pasted('\r(y'), CTRL_X, ')', CTRL_X, 'x', delay=0.3)
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        with open(ed.path('g.c'), 'rb') as f:
            out = f.read()
        assert out == b'if (a) {\n  b;\n}\n(y\n(y\n', out
        # A prompt takes it as typed text.
        ed.keys(CTRL_X, 'f', pasted('other.c'), '\r', delay=0.3)
        ed.wait_for('other.c')
        # A terminal pane's program gets the bytes.
        open_terminal(ed)
        ed.write(pasted('echo pas""ted-it\r'))
        ed.wait_for('pasted-it')
        ed.quit()
        assert b'\x1b[?2004l' in ed.output


def bracketed_paste_views(binary, repo):
    """A view with keys of its own drops a paste: nothing runs or goes in."""
    with Narval(binary, repo) as ed:
        with open(ed.path('a.txt'), 'wb') as f:
            f.write(b'kept\n')
        ed.start('a.txt')
        ed.wait_for('kept')
        ed.keys(CTRL_X, 'd', delay=0.3)  # dired asks for the directory
        ed.keys('\r', delay=0.5)
        ed.wait_for('a.txt')
        ed.keys(pasted('q zzz\rDx'), delay=0.5)
        text = '\n'.join(ed.text())
        assert 'zzz' not in text and 'a.txt' in text, text
        ed.quit()


def daemon_paste(binary, repo):
    """A paste through narval -c, and a window closed in the middle of one:
    the daemon goes on serving."""
    name = daemon_name('paste')
    with Narval(binary, repo) as ed:
        try:
            rc, out = ed.run('--daemon=' + name)
            assert rc == 0, out
            for f in ('a.c', 'b.c'):
                open(ed.path(f), 'wb').close()
            ed.start('-c', '--name=' + name, 'a.c')
            ed.wait_for('a.c')
            ed.keys(pasted('f(\r  "x'), CTRL_X, '\x13', delay=0.4)
            ed.wait_for('File saved')
            with open(ed.path('a.c'), 'rb') as f:
                assert f.read() == b'f(\n  "x\n'
            ed.keys('\x1b[200~never ended', delay=0.3)
            os.kill(ed.pid, signal.SIGKILL)  # the window goes, mid-paste
            time.sleep(1)
            with Narval(binary, repo, home=ed.home) as other:
                other.start('-c', '--name=' + name, 'b.c')
                other.wait_for('b.c')
                other.keys('ok', CTRL_X, '\x13', delay=0.4)
                other.wait_for('File saved')
                other.quit()
            with open(ed.path('b.c'), 'rb') as f:
                assert f.read() == b'ok\n'
        finally:
            rc, out = ed.run('--kill', '--force', '--name=' + name)
        assert rc == 0, out


def clipboard_without_tool(binary, repo):
    """CTRL-y brings a cut back when the clipboard tool fails (over SSH) and
    when it holds nothing new; a working system clipboard still wins. The
    tools here are stand-ins: the real clipboard isn't touched."""
    tools = ('pbcopy', 'pbpaste', 'xclip', 'wl-copy', 'wl-paste')
    broken = dict((name, 'exit 1') for name in tools)
    # Refuses what is copied to it, but still gives what it held before.
    stale = dict(broken, pbpaste='printf old', xclip='case "$*" in *-o) printf old;; *) exit 1;; esac')
    # Takes what is copied, but another program's copy is in it by now.
    working = dict((name, 'cat >/dev/null') for name in tools)
    working.update(pbpaste='printf other', xclip='case "$*" in *-o) printf other;; *) cat >/dev/null;; esac')
    for scripts, expected in ((broken, b'hello\n'), (stale, b'hello\n'),
                              (working, b'other\n')):
        with Narval(binary, repo) as ed:
            bin_dir = ed.path('bin')
            os.mkdir(bin_dir)
            for name, script in scripts.items():
                with open(os.path.join(bin_dir, name), 'w') as f:
                    f.write('#!/bin/sh\n' + script + '\n')
                os.chmod(os.path.join(bin_dir, name), 0o755)
            ed.extra_env = {'PATH': bin_dir + os.pathsep + os.environ['PATH'],
                            'WAYLAND_DISPLAY': ''}
            with open(ed.path('a.txt'), 'wb') as f:
                f.write(b'hello\n')
            ed.start('a.txt')
            ed.wait_for('hello')
            ed.keys('\x0b', delay=0.5)    # CTRL-k
            ed.keys('\x19', delay=0.5)    # CTRL-y
            ed.keys(CTRL_X, '\x13', delay=0.3)
            ed.wait_for('File saved')
            with open(ed.path('a.txt'), 'rb') as f:
                out = f.read()
            ed.quit()
        assert out == expected, (scripts, out)


def control_characters(binary, repo):
    """Control characters in a file are drawn as pictures: they don't reach
    the terminal, which would obey them."""
    with Narval(binary, repo) as ed:
        with open(ed.path('c.txt'), 'wb') as f:
            f.write(b'\x1b[2Ja\0b\x7f\nsecond\n')
        ed.start('c.txt')
        ed.wait_for('\u241b[2Ja\u2400b\u2421')
        ed.wait_for('second')
        ed.quit()


def word_backward(binary, repo):
    """ALT-LEFT goes to the start of the word before the cursor, and stops
    at the start of the file instead of looping there."""
    with Narval(binary, repo) as ed:
        with open(ed.path('w.txt'), 'w') as f:
            f.write('  (one two\n\nlast')
        ed.start('w.txt')
        ed.wait_for('last')
        left = ed.text()[2].index('last')
        ed.keys(DOWN, DOWN, '\x05')
        places = [(2, 0), (0, 7), (0, 3), (0, 0), (0, 0)]
        for row, col in places:
            ed.keys('\x1b[1;3D', delay=0.3)
            at = (ed.screen.cursor.y, ed.screen.cursor.x - left)
            assert at == (row, col), (at, (row, col))
        ed.keys('Z')
        ed.wait_for('Z  (one two')
        ed.quit()


def lisp_errors_reported(binary, repo):
    """A mistake in Lisp code ends that code, with a message, and not the
    editor: a command that needs arguments, a key's function, a hook, a
    loop that never ends."""
    with Narval(binary, repo) as ed:
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define (bad-key) (string-length 5))\n'
                    '(map-key "CTRL-o" bad-key "no-prefix")\n'
                    '(define (forever n) (forever (cons n n)))\n'
                    '(define (endless) (forever 1))\n'
                    '(define (divide) (quotient 1 0))\n'
                    '(define (huge-vector) (make-vector 2000000000))\n'
                    '(define (huge-string) (make-string 2000000000))\n'
                    '(define (huge-list) (make-list 2000000000 1))\n')
        with open(ed.path('a.txt'), 'w') as f:
            f.write('text\n')
        ed.start('a.txt')
        ed.wait_for('text')
        ed.keys('\x0f', delay=0.3)
        ed.wait_for('Error in CTRL-o: missing or wrong argument: expected a string')
        for command, message in (('map-key', 'Error in map-key: missing or wrong argument'),
                                 ('divide', 'Error in divide: division by zero'),
                                 ('endless', 'Error in endless: used too much memory'),
                                 ('huge-vector', 'Error in huge-vector: too long'),
                                 ('huge-string', 'Error in huge-string: too long'),
                                 ('huge-list', 'Error in huge-list: too long')):
            ed.keys('\x1bx', delay=0.3)
            ed.keys(command, '\r', delay=0.3)
            ed.wait_for(message, seconds=40)
        ed.keys('still ', delay=0.3)
        ed.wait_for('still text')
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        ed.quit()


def reverse_search_empty_file(binary, repo):
    """CTRL-r in a buffer with no line at all finds nothing, and that's it."""
    with Narval(binary, repo) as ed:
        open(ed.path('empty.txt'), 'w').close()
        ed.start('empty.txt')
        ed.keys('\x12', delay=0.3)  # CTRL-r
        ed.write('abc\r')
        ed.pump(0.5)
        ed.keys('still here', delay=0.3)
        ed.wait_for('still here')
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        ed.quit()


def prompt_length_limit(binary, repo):
    """A prompt takes no more than its buffer holds, however long the paste;
    and what is typed after TAB shows a shorter name doesn't bring back the
    end of the longer one."""
    with Narval(binary, repo) as ed:
        for name in ('aaaaaaaa.txt', 'ab'):
            with open(ed.path(name), 'w') as f:
                f.write('in ' + name + '\n')
        with open(ed.path('start.txt'), 'w') as f:
            f.write('text\n')
        ed.start('start.txt')
        ed.keys('\x13', delay=0.3)  # CTRL-s
        ed.write('z' * 6000)
        ed.pump(2.0)
        ed.keys('\x1b', delay=0.5)
        ed.wait_for('Aborted')
        # The common "a", then "aaaaaaaa.txt", then "ab"; "Z" after that.
        ed.keys(CTRL_X, 'f', delay=0.3)
        ed.keys('a', '\t', '\t', '\t', delay=0.3)
        ed.keys('Z', delay=0.3)
        ed.keys('\r', delay=0.6)
        ed.keys('new', delay=0.3)
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        assert os.path.exists(ed.path('abZ')), sorted(os.listdir(ed.home))
        ed.quit()


def autosave_copy_path(ed, name):
    """Where the autosave copy of HOME/`name` goes, for a short path."""
    full = os.path.realpath(ed.path(name)).replace('/', '!')
    return os.path.join(ed.path('.narval/autosave'), full)


def autosave_recovery_answers(binary, repo):
    """Only "n" throws unrecovered changes away: after ESC or a typo the
    copy is put aside, out of the way of the next autosave."""
    with Narval(binary, repo, cols=200) as ed:
        os.makedirs(ed.path('.narval/autosave'))
        answers = (('yes.txt', 'y\r'), ('esc.txt', '\x1b'), ('typo.txt', 'q\r'), ('no.txt', 'n\r'))
        for name, _ in answers:
            with open(ed.path(name), 'w') as f:
                f.write('on disk\n')
            os.utime(ed.path(name), (1000000000, 1000000000))
            with open(autosave_copy_path(ed, name), 'w') as f:
                f.write('unsaved work of %s\n' % name)
        ed.start(*[name for name, _ in answers])
        for name, answer in answers:
            ed.wait_for('%s has unsaved changes' % name)
            ed.write(answer)
            ed.pump(1.0)
        ed.wait_for('unsaved work of yes.txt')
        kept = {}
        for entry in os.listdir(ed.path('.narval/autosave')):
            if entry.startswith('kept-'):
                with open(os.path.join(ed.path('.narval/autosave'), entry)) as f:
                    kept[entry.rsplit('-', 1)[1]] = f.read()
        assert kept == {'esc.txt': 'unsaved work of esc.txt\n',
                        'typo.txt': 'unsaved work of typo.txt\n'}, kept
        for name in ('esc.txt', 'typo.txt', 'no.txt'):
            assert not os.path.exists(autosave_copy_path(ed, name)), name
        ed.quit()


def autosave_long_path(binary, repo):
    """A file whose path is longer than a file name can be still gets its
    autosave copy, which is offered when it is opened again."""
    with Narval(binary, repo, cols=120) as ed:
        folder = os.path.join('d' * 100, 'e' * 100)
        os.makedirs(ed.path(folder))
        name = os.path.join(folder, 'f' * 60 + '.txt')
        with open(ed.path(name), 'w') as f:
            f.write('on disk\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define AUTOSAVE-INTERVAL 1)\n')
        ed.start(name)
        ed.keys('typed ', delay=0.3)
        ed.pump(3.0)
        copies = os.listdir(ed.path('.narval/autosave'))
        assert len(copies) == 1 and len(copies[0]) <= 251 and copies[0].endswith('.txt'), copies
        with open(os.path.join(ed.path('.narval/autosave'), copies[0])) as f:
            assert f.read() == 'typed on disk\n'
        ed.quit()


def autosave_failure_said(binary, repo):
    """A copy that can't be written is said on screen, not only logged."""
    with Narval(binary, repo, cols=120) as ed:
        # A file where the autosave folder should be.
        with open(ed.path('.narval/autosave'), 'w') as f:
            f.write('')
        with open(ed.path('a.txt'), 'w') as f:
            f.write('text\n')
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'a') as f:
            f.write('\n(define AUTOSAVE-INTERVAL 1)\n')
        ed.start('a.txt')
        ed.keys('typed ', delay=0.3)
        ed.wait_for('Autosave failed')
        ed.quit()


def git_runs_no_repository_program(binary, repo):
    """Opening a file runs git, which must not run the program the
    repository's own config names (core.fsmonitor, diff.external)."""
    if not git_available():
        raise Skip('git is not installed')
    with Narval(binary, repo) as ed:
        os.makedirs(ed.path('proj'))
        with open(ed.path('proj/a.txt'), 'w') as f:
            f.write('one\n')
        git('-C', ed.path('proj'), 'init', '-q')
        git('-C', ed.path('proj'), 'add', 'a.txt')
        hook = ed.path('hook.sh')
        with open(hook, 'w') as f:
            f.write('#!/bin/sh\ntouch "%s"\n' % ed.path('ran'))
        os.chmod(hook, 0o755)
        git('-C', ed.path('proj'), 'config', 'core.fsmonitor', hook)
        git('-C', ed.path('proj'), 'config', 'diff.external', hook)
        # The hook does run for a plain git: the test would see it.
        git('-C', ed.path('proj'), 'status')
        assert os.path.exists(ed.path('ran'))
        os.remove(ed.path('ran'))
        with open(ed.path('proj/a.txt'), 'w') as f:
            f.write('one\ntwo\n')
        ed.start('proj/a.txt')
        ed.wait_for('two')
        ed.pump(2.0)  # the project's words are listed a little at a time
        ed.keys(CTRL_X, '\x13', delay=0.5)
        assert not os.path.exists(ed.path('ran'))
        ed.quit()


def word_motion_at_folded_end(binary, repo):
    """ALT-Right before a folded block that ends the file stops there."""
    with Narval(binary, repo) as ed:
        with open(ed.path('a.txt'), 'w') as f:
            f.write('def a():\n    x = 1\n    y = 2\n')
        ed.start('a.txt')
        ed.wait_for('y = 2')
        ed.keys(CTRL_X, '\t', delay=0.3)
        ed.wait_for('2 lines')
        ed.keys(*['\x1b[1;3C'] * 4, delay=0.5)
        assert not any('memory' in line or 'Error' in line for line in ed.text()), ed.text()
        assert 'Ln 1/' in ed.text()[-2] + ed.text()[-1], ed.text()
        ed.keys('!', delay=0.3)
        ed.wait_for('def a():!')
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        ed.quit()


def broken_config_starts(binary, repo):
    """A config whose code is wrong still starts, naming the file and line;
    --no-config starts without reading it at all."""
    with Narval(binary, repo) as ed:
        with open(ed.path('.narval/packages/personal-config/init.lisp'), 'w') as f:
            f.write('(map-key "CTRL-t")\n(define (after) 1)\n')
        with open(ed.path('a.txt'), 'w') as f:
            f.write('text\n')
        ed.start('a.txt')
        ed.wait_for('init.lisp:1: missing or wrong argument')
        ed.quit()
    with Narval(binary, repo) as ed:
        with open(ed.path('.narval/config/init.lisp'), 'w') as f:
            f.write('(define (f) (f))\n(f)\n')
        with open(ed.path('a.txt'), 'w') as f:
            f.write('text\n')
        ed.start('--no-config', 'a.txt')
        ed.wait_for('Started without the config')
        ed.keys('new ', delay=0.3)
        ed.wait_for('new text')
        ed.keys('\r', DOWN, UP, '\t', delay=0.2)
        ed.keys(CTRL_X, '\x13', delay=0.3)
        ed.wait_for('File saved')
        ed.keys(CTRL_X, 'c', delay=0.5)
        ed.wait_for('(define (f) (f))')
        ed.quit()


def read_only_cursor(binary, repo):
    """Typing in a read-only buffer leaves the cursor where it is."""
    with Narval(binary, repo) as ed:
        ed.start()
        ed.pump(0.5)
        ed.keys(CTRL_X, 'h', 'b', delay=0.4)  # the key bindings, read-only
        ed.keys('\x05', delay=0.3)
        before = (ed.screen.cursor.x, ed.screen.cursor.y)
        ed.keys('x', 'y', '\x7f', 'z', delay=0.2)
        after = (ed.screen.cursor.x, ed.screen.cursor.y)
        assert after == before, (before, after)
        ed.keys('\x1b[D', delay=0.2)
        assert ed.screen.cursor.x == max(before[0] - 1, 0), ed.screen.cursor.x
        ed.quit()


def unsaved_quit_message(binary, repo):
    """The warning when quitting with unsaved changes names the keys that
    quit (CTRL-x CTRL-c), not Ctrl-Q, which does nothing; pressing them a
    second time does quit."""
    with Narval(binary, repo, cols=100) as ed:
        with open(ed.path('a.txt'), 'w') as f:
            f.write('alpha\n')
        ed.start('a.txt')
        ed.wait_for('alpha')
        ed.keys('X', delay=0.2)
        ed.keys(CTRL_X, '\x03', delay=0.4)
        ed.wait_for('CTRL-x CTRL-c again to quit anyway')
        assert not any('Ctrl-Q' in line or 'Ctrl-q' in line for line in ed.text()), ed.text()
        ed.keys(CTRL_X, '\x03', delay=0.4)
        status = ed.wait_exit(10)
        assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0, status
        with open(ed.path('a.txt')) as f:
            assert f.read() == 'alpha\n'  # nothing was saved


def make_folder(ed, name='sub'):
    os.makedirs(ed.path(name + '/inner'))
    with open(ed.path(name + '/one.txt'), 'w') as f:
        f.write('hello from one\n')
    with open(ed.path(name + '/two.c'), 'w') as f:
        f.write('int two;\n')


def open_folder_at_start(binary, repo):
    """`narval some-folder` lists the folder (dired: ENTER opens the entry
    under the cursor) instead of opening an empty file named after it;
    `narval .`, a trailing slash and a mix of files and folders do the
    same."""
    with Narval(binary, repo) as ed:
        make_folder(ed)
        ed.start('sub')
        ed.wait_for('one.txt')
        screen = '\n'.join(ed.text())
        assert 'inner/' in screen and 'two.c' in screen, screen
        ed.keys(DOWN, delay=0.2)  # from inner/ to one.txt
        ed.keys('\r', delay=0.5)
        ed.wait_for('hello from one')
        ed.quit()
        assert not os.path.exists(ed.path('sub.tmp'))
    with Narval(binary, repo) as ed:
        make_folder(ed)
        ed.start('.')
        ed.wait_for('sub/')
        ed.quit()
    with Narval(binary, repo) as ed:
        make_folder(ed)
        ed.start('sub/')
        ed.wait_for('two.c')
        ed.quit()
    with Narval(binary, repo) as ed:
        make_folder(ed)
        with open(ed.path('a.txt'), 'w') as f:
            f.write('alpha\n')
        ed.start('a.txt', 'sub')
        ed.wait_for('alpha')  # the first argument is the one shown
        ed.keys(CTRL_X, 'b', delay=0.4)
        screen = '\n'.join(ed.text())
        assert 'a.txt' in screen and 'dired' in screen, screen
        ed.keys('\x1b', delay=0.2)
        ed.quit()
        for name in ('sub', 'sub/inner'):
            assert os.path.isdir(ed.path(name)), name
    with Narval(binary, repo) as ed:
        make_folder(ed)
        with open(ed.path('a.txt'), 'w') as f:
            f.write('alpha\n')
        ed.start('sub', 'a.txt')
        ed.wait_for('one.txt')
        ed.quit()


def open_folder_without_dired(binary, repo):
    """With no config (so no dired package), a folder is still listed, in a
    read-only buffer: names, folders first, with a trailing slash. It can't
    be typed in."""
    with Narval(binary, repo) as ed:
        make_folder(ed)
        ed.start('--no-config', 'sub')
        ed.wait_for('one.txt')
        lines = [line.strip() for line in ed.text()]
        names = [line for line in lines if line in ('inner/', 'one.txt', 'two.c')]
        assert names == ['inner/', 'one.txt', 'two.c'], lines
        ed.keys('Z', delay=0.3)
        ed.wait_for('read-only')
        assert not any(line.strip() == 'Zinner/' for line in ed.text())
        ed.quit()
        assert os.listdir(ed.path('sub')) == ['inner', 'one.txt', 'two.c'] or \
            sorted(os.listdir(ed.path('sub'))) == ['inner', 'one.txt', 'two.c']


def open_folder_in_editor(binary, repo):
    """CTRL-x f on a folder, as on the command line, lists the folder (and
    changes nothing on disk); a file still opens as before."""
    with Narval(binary, repo) as ed:
        make_folder(ed)
        with open(ed.path('a.txt'), 'w') as f:
            f.write('alpha\n')
        ed.start('a.txt')
        ed.wait_for('alpha')
        ed.keys(CTRL_X, 'f', delay=0.4)
        ed.keys(*'sub', delay=0.05)
        ed.keys('\r', delay=0.6)
        ed.wait_for('one.txt')
        screen = '\n'.join(ed.text())
        assert 'inner/' in screen and 'two.c' in screen, screen
        assert sorted(os.listdir(ed.path('sub'))) == ['inner', 'one.txt', 'two.c']
        # back to a file: ENTER on a file entry opens it for editing
        ed.keys(DOWN, delay=0.2)
        ed.keys('\r', delay=0.5)
        ed.wait_for('hello from one')
        ed.keys('Y', delay=0.2)
        ed.keys(CTRL_X, '\x13', delay=0.4)
        with open(ed.path('sub/one.txt')) as f:
            assert f.read() == 'Yhello from one\n'
        ed.quit()


def start_screen(binary, repo):
    """The start screen comes whole in the largest size its window fits,
    also after a resize or a split, and typing in it says why nothing
    happens."""
    with open(os.path.join(repo, 'assets', 'narval.txt')) as f:
        large, small = [page.split('\n') for page in f.read().split('\n%%\n')]

    def check(ed, lines):
        ed.wait_for('NARVAL - VERSION')
        ed.pump(0.3)
        screen = '\n'.join(ed.text())
        for line in lines:
            assert line.rstrip() in screen, (line, screen)
        assert not any(row.split()[1:] == ['%%'] for row in ed.text()), screen

    for rows, cols, lines in ((24, 80, small), (33, 139, large), (34, 110, large)):
        with Narval(binary, repo, rows=rows, cols=cols) as ed:
            ed.start()
            check(ed, lines)
            ed.quit()
    with Narval(binary, repo, rows=50, cols=160) as ed:
        ed.start()
        for rows, cols, lines in ((24, 80, small), (34, 110, large), (50, 160, large)):
            ed.resize(rows, cols)
            check(ed, lines)
        ed.keys(CTRL_X, '"', delay=0.5)  # side by side: each half gets a smaller one
        assert 'reload them' in '\n'.join(ed.text()), ed.text()
        ed.keys(CTRL_X, '&', delay=0.5)
        for key in ('x', '\x7f', '\r'):
            ed.keys(CTRL_X, 'b', '\x1b', delay=0.2)  # another message there
            ed.keys(key, delay=0.2)
            ed.wait_for('This buffer is read-only')
        ed.quit()


TESTS = [
    ('code-folding', code_folding),
    ('breakpoint-gutter', breakpoint_gutter),
    ('pane-cursors', pane_cursors),
    ('mouse-wheel-and-click', mouse_wheel_and_click),
    ('mouse-select', mouse_select),
    ('mouse-split-panes', mouse_split_panes),
    ('close-panes', close_panes),
    ('daemon-mouse', daemon_mouse),
    ('debugger-gdb', debugger_gdb),
    ('debugger-attach', debugger_attach),
    ('debugger-lldb', debugger_lldb),
    ('debugger-attach-lldb', debugger_attach_lldb),
    ('prompt-wide-characters', prompt_wide_characters),
    ('debugger-lldb-messages', debugger_lldb_messages),
    ('debugger-lldb-stdin', debugger_lldb_stdin),
    ('debugger-lldb-terminal', debugger_lldb_terminal),
    ('debugger-python-in-terminal', debugger_python_in_terminal),
    ('debugger-over-tcp', debugger_over_tcp),
    ('debugger-logpoints', debugger_logpoints),
    ('debugger-exceptions', debugger_exceptions),
    ('debugger-watches', debugger_watches),
    ('terminal-app-shift-function-keys', terminal_app_shift_function_keys),
    ('modified-keys', modified_keys),
    ('terminal-modified-keys', terminal_modified_keys),
    ('super-keys', super_keys),
    ('tab-completion-list', tab_completion_list),
    ('project-root-start', project_root_start),
    ('lsp-snippet-completion', lsp_snippet_completion),
    ('lsp-snippets-off', lsp_snippets_off),
    ('jump-list', jump_list),
    ('jump-list-references', jump_list_references),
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
    ('editor-wait-standalone', editor_wait_standalone),
    ('editor-wait-daemon', editor_wait_daemon),
    ('command-line-help', command_line_help),
    ('command-line-unknown-option', command_line_unknown_option),
    ('command-line-double-dash', command_line_double_dash),
    ('terminal-long-burst', terminal_long_burst),
    ('stm32-build-and-flash', stm32_build_and_flash),
    ('stm32-build-failure-stops', stm32_build_failure_stops),
    ('stm32-project-settings', stm32_project_settings),
    ('stm32-debug', stm32_debug),
    ('debug-log-buffer', debug_log_buffer),
    ('config-reload', config_reload),
    ('dashboard-on-start', dashboard_on_start),
    ('dashboard-on-switch', dashboard_on_switch),
    ('dashboard-git-after-switch', dashboard_git_after_switch),
    ('dashboard-extended', dashboard_extended),
    ('session-restore', session_restore),
    ('session-switch', session_switch),
    ('memory-inspector', memory_inspector),
    ('reverse-search-empty-file', reverse_search_empty_file),
    ('prompt-length-limit', prompt_length_limit),
    ('autosave-recovery-answers', autosave_recovery_answers),
    ('autosave-long-path', autosave_long_path),
    ('autosave-failure-said', autosave_failure_said),
    ('git-runs-no-repository-program', git_runs_no_repository_program),
    ('word-motion-at-folded-end', word_motion_at_folded_end),
    ('lsp-positions-utf8', lsp_positions_utf8),
    ('lsp-positions-utf16', lsp_positions_utf16),
    ('lsp-highlight-utf8', lsp_highlight_utf8),
    ('lsp-highlight-utf16', lsp_highlight_utf16),
    ('lsp-highlight-edit', lsp_highlight_edit),
    ('lsp-highlight-range', lsp_highlight_range),
    ('lsp-highlight-refresh', lsp_highlight_refresh),
    ('compile-flags-sent', compile_flags_sent),
    ('compile-flags-clangd', compile_flags_clangd),
    ('compile-flags-cross', compile_flags_cross),
    ('compile-errors', compile_errors),
    ('compile-formats', compile_formats),
    ('compile-output', compile_output),
    ('compile-follow', compile_follow),
    ('compile-saves', compile_saves),
    ('compile-detected-tasks', compile_detected_tasks),
    ('compile-directories', compile_directories),
    ('compile-project-settings', compile_project_settings),
    ('compile-kill', compile_kill),
    ('word-completion', word_completion),
    ('word-completion-with-server', word_completion_with_server),
    ('word-completion-slow-server', word_completion_slow_server),
    ('project-search-while-working', project_search_while_working),
    ('project-search-background', project_search_background),
    ('save-keeps-bytes', save_keeps_bytes),
    ('tab-columns', tab_columns),
    ('tab-indentation', tab_indentation),
    ('smart-delimiters', smart_delimiters),
    ('bracketed-paste', bracketed_paste),
    ('bracketed-paste-views', bracketed_paste_views),
    ('daemon-paste', daemon_paste),
    ('clipboard-without-tool', clipboard_without_tool),
    ('control-characters', control_characters),
    ('word-backward', word_backward),
    ('lisp-errors-reported', lisp_errors_reported),
    ('broken-config-starts', broken_config_starts),
    ('read-only-cursor', read_only_cursor),
    ('start-screen', start_screen),
    ('unsaved-quit-message', unsaved_quit_message),
    ('open-folder-at-start', open_folder_at_start),
    ('open-folder-without-dired', open_folder_without_dired),
    ('open-folder-in-editor', open_folder_in_editor),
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
