#!/usr/bin/env python3
"""A language server for tools/pty_tests.py's lsp_highlight tests: it answers
textDocument/documentHighlight, semanticTokens/full and inlayHint for a
made-up language, so the editor's drawing can be checked without a real one.

    fake_highlight_ls.py utf8|utf16

utf8 agrees to UTF-8 positions (positionEncoding "utf-8"), utf16 doesn't,
and counts columns in UTF-16 code units as the protocol's default says.

The language: "foo" and "old_name" are functions (the second one deprecated),
"baz" is a parameter, any other word is a variable. In a document, every use
of the word under the cursor is highlighted; one followed by "=" is a write.
"baz" right after a "(" gets an inlay hint, "n:".

The environment says how it misbehaves:
  FAKE_LS_FAIL_ONCE=1      the first semanticTokens request gets ContentModified
  FAKE_LS_DELAY_AFTER=n    from the n+1st semanticTokens request on, the answer
                           comes FAKE_LS_DELAY_MS (default 1500) late
  FAKE_LS_RANGE_ONLY=1     answers semanticTokens/range only (as a server that can't do whole
                           files does); logged as "range first-last" (the rows asked for)
  FAKE_LS_REFRESH=1        on the first tokens request, asks the editor for a refresh before
                           answering, and from then on "bar" is a function too
  FAKE_LS_LOG=path         every request is logged there ("method line:col")
"""
import json
import os
import re
import sys
import time

MODE = sys.argv[1] if len(sys.argv) > 1 else 'utf16'
LOG = os.environ.get('FAKE_LS_LOG')
FAIL_ONCE = os.environ.get('FAKE_LS_FAIL_ONCE') == '1'
DELAY_AFTER = int(os.environ.get('FAKE_LS_DELAY_AFTER', '-1'))
DELAY_MS = int(os.environ.get('FAKE_LS_DELAY_MS', '1500'))
RANGE_ONLY = os.environ.get('FAKE_LS_RANGE_ONLY') == '1'
REFRESH = os.environ.get('FAKE_LS_REFRESH') == '1'

docs = {}
token_requests = 0

TYPES = ['function', 'parameter', 'variable']
FUNCTIONS = {'foo': 0, 'old_name': 0}
WORD = re.compile(r'[A-Za-z_][A-Za-z_0-9]*')


def units(text):
    """What `text` counts for in the columns this server was told to use."""
    if MODE == 'utf8':
        return len(text.encode('utf-8'))
    return len(text.encode('utf-16-le')) // 2


def index_at(line, column):
    """The character index of a column of `line`, in the server's units."""
    acc = 0
    for i, char in enumerate(line):
        if acc >= column:
            return i
        acc += units(char)
    return len(line)


def read_message():
    length = None
    while True:
        header = sys.stdin.buffer.readline()
        if not header:
            return None
        header = header.strip()
        if not header:
            break
        if header.lower().startswith(b'content-length:'):
            length = int(header.split(b':')[1])
    return json.loads(sys.stdin.buffer.read(length))


def send(message):
    body = json.dumps(message).encode()
    sys.stdout.buffer.write(b'Content-Length: %d\r\n\r\n' % len(body) + body)
    sys.stdout.buffer.flush()


def log(text):
    if LOG:
        with open(LOG, 'a') as f:
            f.write(text + '\n')


def semantic_tokens(text, first=0, last=None):
    """The tokens of the rows [first, last), positions relative to the one
    before (the first to the start of the document, as the protocol has it)."""
    data = []
    last_line = last_col = 0
    for number, line in enumerate(text.split('\n')):
        if number < first or (last is not None and number >= last):
            continue
        for m in WORD.finditer(line):
            word = m.group(0)
            kind = FUNCTIONS.get(word, 1 if word == 'baz' else 2)
            mods = 1 if word == 'old_name' else 0
            col = units(line[:m.start()])
            delta_line = number - last_line
            delta_col = col - last_col if delta_line == 0 else col
            data += [delta_line, delta_col, units(word), kind, mods]
            last_line, last_col = number, col
    return data


def highlights(text, line_no, column):
    lines = text.split('\n')
    if line_no >= len(lines):
        return None
    line = lines[line_no]
    index = index_at(line, column)
    word = None
    for m in WORD.finditer(line):
        if m.start() <= index <= m.end():
            word = m.group(0)
    if not word:
        return None
    result = []
    for number, text_line in enumerate(lines):
        for m in re.finditer(r'\b%s\b' % re.escape(word), text_line):
            write = re.match(r'\s*=[^=]', text_line[m.end():])
            result.append({
                'range': {'start': {'line': number, 'character': units(text_line[:m.start()])},
                          'end': {'line': number, 'character': units(text_line[:m.end()])}},
                'kind': 3 if write else 2})
    return result


def inlay_hints(text):
    hints = []
    for number, line in enumerate(text.split('\n')):
        for m in re.finditer(r'\((baz)\b', line):
            hints.append({'position': {'line': number, 'character': units(line[:m.start(1)])},
                          'label': 'n:', 'kind': 2})
    return hints


def handle(msg):
    global token_requests
    method = msg.get('method')
    params = msg.get('params') or {}
    ident = msg.get('id')
    if method == 'initialize':
        caps = {
            'textDocumentSync': {'openClose': True, 'change': 1},
            'documentHighlightProvider': True,
            'inlayHintProvider': True,
            'semanticTokensProvider': {
                'legend': {'tokenTypes': TYPES, 'tokenModifiers': ['deprecated']},
                'full': not RANGE_ONLY, 'range': RANGE_ONLY},
        }
        if MODE == 'utf8':
            caps['positionEncoding'] = 'utf-8'
        send({'jsonrpc': '2.0', 'id': ident, 'result': {'capabilities': caps}})
    elif method == 'textDocument/didOpen':
        item = params['textDocument']
        docs[item['uri']] = item['text']
    elif method == 'textDocument/didChange':
        docs[params['textDocument']['uri']] = params['contentChanges'][-1]['text']
    elif method == 'textDocument/semanticTokens/full':
        token_requests += 1
        log('semanticTokens')
        if FAIL_ONCE and token_requests == 1:
            send({'jsonrpc': '2.0', 'id': ident,
                  'error': {'code': -32801, 'message': 'content modified'}})
            return
        if 0 <= DELAY_AFTER < token_requests:
            time.sleep(DELAY_MS / 1000.0)
        text = docs.get(params['textDocument']['uri'], '')
        data = semantic_tokens(text)
        if REFRESH and token_requests == 1:
            # What it says changes while this answer is on its way: the
            # editor must not take the answer for the latest.
            FUNCTIONS['bar'] = 0
            send({'jsonrpc': '2.0', 'id': 'refresh-1',
                  'method': 'workspace/semanticTokens/refresh'})
        send({'jsonrpc': '2.0', 'id': ident, 'result': {'data': data}})
    elif method == 'textDocument/semanticTokens/range':
        token_requests += 1
        rows = params['range']
        log('range %d-%d' % (rows['start']['line'], rows['end']['line']))
        text = docs.get(params['textDocument']['uri'], '')
        send({'jsonrpc': '2.0', 'id': ident,
              'result': {'data': semantic_tokens(text, rows['start']['line'], rows['end']['line'])}})
    elif method == 'textDocument/documentHighlight':
        pos = params['position']
        log('documentHighlight %d:%d' % (pos['line'], pos['character']))
        text = docs.get(params['textDocument']['uri'], '')
        send({'jsonrpc': '2.0', 'id': ident,
              'result': highlights(text, pos['line'], pos['character'])})
    elif method == 'textDocument/inlayHint':
        text = docs.get(params['textDocument']['uri'], '')
        send({'jsonrpc': '2.0', 'id': ident, 'result': inlay_hints(text)})
    elif method == 'shutdown':
        send({'jsonrpc': '2.0', 'id': ident, 'result': None})
    elif method == 'exit':
        sys.exit(0)
    elif ident is not None and method:
        # Symbols and the like: nothing to say, but the editor waits.
        send({'jsonrpc': '2.0', 'id': ident, 'result': None})


def main():
    while True:
        msg = read_message()
        if msg is None:
            return
        handle(msg)


if __name__ == '__main__':
    main()
