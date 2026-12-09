#!/usr/bin/env python3
"""Rebuild steps_all.json (every tool step of every branch, in order, with its result) from the chat export.

usage: extract_steps.py <export zip or chat.json> [out=steps_all.json]
The export is the "Everything (ZIP)" of the claude-chat-full-export userscript (chat.json inside).
"""
import json, sys, zipfile

src = sys.argv[1]
out = sys.argv[2] if len(sys.argv) > 2 else 'steps_all.json'
if src.endswith('.zip'):
    with zipfile.ZipFile(src) as z:
        d = json.loads(z.read('chat.json'))
else:
    d = json.load(open(src))
by = {m['uuid']: m for m in d['chat_messages']}
main = set()
u = d['current_leaf_message_uuid']
while u in by:
    main.add(u)
    u = by[u]['parent_message_uuid']
steps, res = [], {}
for m in d['chat_messages']:
    for k, b in enumerate(m['content']):
        if b['type'] == 'tool_use':
            steps.append({'id': b.get('id'), 'tool': b['name'], 'input': b.get('input', {}), 't': b.get('start_timestamp') or m['created_at'],
                          'mt': m['created_at'], 'k': k, 'main': m['uuid'] in main, 'msg': m['uuid']})
        elif b['type'] == 'tool_result':
            c = b.get('content')
            txt = c if isinstance(c, str) else '\n'.join(x.get('text', '') for x in (c or []) if isinstance(x, dict))
            res[b.get('tool_use_id')] = (txt, b.get('is_error', False))
for s in steps:
    r = res.get(s['id'])
    s['result'], s['error'] = (r[0], r[1]) if r else (None, None)
steps.sort(key=lambda s: (s['mt'], s['k']))  # message time, then block order (block timestamps can be batch-equal)
for i, s in enumerate(steps):
    s['n'] = i + 1
json.dump(steps, open(out, 'w'))
print(len(steps), 'steps ->', out)
