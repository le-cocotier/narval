#!/usr/bin/env python3
"""A tiny language server for narval's pty tests (tools/pty_tests.py).

    fake_lsp_server.py [LOG_FILE]

It speaks just enough LSP over stdio: it answers `initialize`, offers one
completion (`greet`, as a snippet when the client said it understands them,
else as plain text), answers go-to-definition with line 3, column 4 of
`b.zz` in the project root, answers every references request with line 2
of it, and answers every other request with null.
LOG_FILE, when given, receives the client's completion capabilities.
FAKE_LSP_COMPLETION_DELAY_MS in the environment makes completions that late.
FAKE_LSP_MESSAGES names a file each message received is added to, one per line.
"""
import json
import os
import sys
import time


def read_message():
    length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.strip()
        if not line:
            break
        if line.lower().startswith(b'content-length:'):
            length = int(line.split(b':')[1])
    if length is None:
        return None
    return json.loads(sys.stdin.buffer.read(length))


def send(message):
    body = json.dumps(message).encode()
    sys.stdout.buffer.write(b'Content-Length: %d\r\n\r\n' % len(body) + body)
    sys.stdout.buffer.flush()


def main():
    log = sys.argv[1] if len(sys.argv) > 1 else None
    root = ''
    snippets = False
    while True:
        message = read_message()
        if message is None:
            return
        if os.environ.get('FAKE_LSP_MESSAGES'):
            with open(os.environ['FAKE_LSP_MESSAGES'], 'a') as f:
                f.write(json.dumps(message) + '\n')
        method = message.get('method')
        ident = message.get('id')
        if method == 'initialize':
            params = message.get('params', {})
            root = params.get('rootUri') or ''
            caps = (params.get('capabilities', {}).get('textDocument', {})
                    .get('completion', {}).get('completionItem', {}))
            snippets = bool(caps.get('snippetSupport'))
            if log:
                with open(log, 'w') as f:
                    json.dump(caps, f)
            send({'jsonrpc': '2.0', 'id': ident, 'result': {'capabilities': {
                'textDocumentSync': 1,
                'completionProvider': {'triggerCharacters': ['.']},
                'definitionProvider': True,
                'referencesProvider': True}}})
        elif method == 'textDocument/completion':
            time.sleep(int(os.environ.get('FAKE_LSP_COMPLETION_DELAY_MS', '0')) / 1000)
            if snippets:
                item = {'label': 'greet', 'kind': 3, 'insertTextFormat': 2,
                        'insertText': 'greet(${1:name}, ${2:times})$0'}
            else:
                item = {'label': 'greet', 'kind': 3, 'insertText': 'greet'}
            send({'jsonrpc': '2.0', 'id': ident,
                  'result': {'isIncomplete': False, 'items': [item]}})
        elif method == 'textDocument/definition':
            send({'jsonrpc': '2.0', 'id': ident, 'result': [{
                'uri': root + '/b.zz',
                'range': {'start': {'line': 2, 'character': 3},
                          'end': {'line': 2, 'character': 8}}}]})
        elif method == 'textDocument/references':
            send({'jsonrpc': '2.0', 'id': ident, 'result': [{
                'uri': root + '/b.zz',
                'range': {'start': {'line': 1, 'character': 0},
                          'end': {'line': 1, 'character': 4}}}]})
        elif method == 'shutdown':
            send({'jsonrpc': '2.0', 'id': ident, 'result': None})
        elif method == 'exit':
            return
        elif ident is not None and method:
            send({'jsonrpc': '2.0', 'id': ident, 'result': None})


if __name__ == '__main__':
    main()
