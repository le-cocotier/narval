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
FAKE_LSP_POSITIONS=utf-8 or utf-16 makes it work on the document it was given,
counting columns in that encoding (utf-8 only if the client offers it, as the
protocol says): definition is the first use of the word at the position, rename
renames every use of it, and formatting turns each "fmt_me" into "done" — with
FAKE_LSP_WHOLE_FORMAT=1, by replacing the whole document, up to the line after
its last one.
"""
import json
import os
import re
import sys
import time


def units(text, utf8):
    """How many columns `text` is, in the server's encoding."""
    if utf8:
        return len(text.encode())
    return len(text.encode('utf-16-le')) // 2


def word_at(line, column, utf8):
    """The word covering the server's column `column` of `line`, or None."""
    for match in re.finditer(r'\w+', line):
        if units(line[:match.start()], utf8) <= column < units(line[:match.end()], utf8):
            return match.group(0)
    return None


def uses(text, word, utf8):
    """The range of every use of `word` in `text`."""
    found = []
    for number, line in enumerate(text.split('\n')):
        for match in re.finditer(r'\b%s\b' % re.escape(word), line):
            found.append({'start': {'line': number, 'character': units(line[:match.start()], utf8)},
                          'end': {'line': number, 'character': units(line[:match.end()], utf8)}})
    return found


def answer_about_text(method, params, documents, utf8):
    """The result of a request answered from the document itself."""
    uri = params['textDocument']['uri']
    text = documents[uri]
    if method == 'textDocument/formatting':
        if os.environ.get('FAKE_LSP_WHOLE_FORMAT'):
            return [{'range': {'start': {'line': 0, 'character': 0},
                               'end': {'line': text.count('\n') + 1, 'character': 0}},
                     'newText': text.rstrip('\n').replace('fmt_me', 'done') + '\n'}]
        return [{'range': r, 'newText': 'done'} for r in uses(text, 'fmt_me', utf8)]
    position = params['position']
    word = word_at(text.split('\n')[position['line']], position['character'], utf8)
    if word is None:
        return None
    if method == 'textDocument/definition':
        return [{'uri': uri, 'range': uses(text, word, utf8)[0]}]
    return {'changes': {uri: [{'range': r, 'newText': params['newName']}
                              for r in uses(text, word, utf8)]}}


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
    positions = os.environ.get('FAKE_LSP_POSITIONS')
    utf8 = False
    documents = {}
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
            capabilities = {'textDocumentSync': 1,
                            'completionProvider': {'triggerCharacters': ['.']},
                            'definitionProvider': True,
                            'referencesProvider': True}
            if positions:
                offered = params.get('capabilities', {}).get('general', {}).get('positionEncodings', [])
                utf8 = positions == 'utf-8' and 'utf-8' in offered
                if utf8:
                    capabilities['positionEncoding'] = 'utf-8'
                capabilities['renameProvider'] = True
                capabilities['documentFormattingProvider'] = True
            send({'jsonrpc': '2.0', 'id': ident, 'result': {'capabilities': capabilities}})
        elif positions and method == 'textDocument/didOpen':
            item = message['params']['textDocument']
            documents[item['uri']] = item['text']
        elif positions and method == 'textDocument/didChange':
            documents[message['params']['textDocument']['uri']] = \
                message['params']['contentChanges'][-1]['text']
        elif positions and method in ('textDocument/definition', 'textDocument/rename',
                                      'textDocument/formatting'):
            send({'jsonrpc': '2.0', 'id': ident,
                  'result': answer_about_text(method, message['params'], documents, utf8)})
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
