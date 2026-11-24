#!/usr/bin/env python3
"""Drive a running QEMU through its monitor socket.

Usage: qemu_monitor.py [--sock PATH] [--outdir DIR] ACTION...

Actions:
  "shot NAME"     save a screenshot as DIR/NAME.png
  "sleep SECS"    wait
  "type TEXT"     type TEXT with sendkey (US layout)
  anything else   sent verbatim as a monitor command, e.g. "sendkey alt-n"
"""
import argparse
import socket
import time

from PIL import Image

KEYMAP = {
    ' ': 'spc', '.': 'dot', '\\': 'backslash', '/': 'slash', '-': 'minus',
    '>': 'shift-dot', '<': 'shift-comma', ':': 'shift-semicolon',
    '_': 'shift-minus', '&': 'shift-7', '(': 'shift-9', ')': 'shift-0',
    '"': 'shift-apostrophe', '=': 'equal', ',': 'comma',
}


def key_for(ch):
    if ch in KEYMAP:
        return KEYMAP[ch]
    if ch.isupper():
        return 'shift-' + ch.lower()
    return ch


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sock', default='mon.sock')
    ap.add_argument('--outdir', default='.')
    ap.add_argument('actions', nargs='+')
    args = ap.parse_args()

    s = socket.socket(socket.AF_UNIX)
    s.connect(args.sock)
    time.sleep(0.3)
    s.recv(65536)

    def send(cmd, wait=0.4):
        s.send((cmd + '\n').encode())
        time.sleep(wait)
        s.recv(65536)

    for action in args.actions:
        if action.startswith('shot '):
            name = action.split(None, 1)[1]
            ppm = f'{args.outdir}/{name}.ppm'
            send(f'screendump {ppm}', 1.5)
            Image.open(ppm).save(f'{args.outdir}/{name}.png')
        elif action.startswith('sleep '):
            time.sleep(float(action.split()[1]))
        elif action.startswith('type '):
            for ch in action[5:]:
                send(f'sendkey {key_for(ch)}', 0.15)
        else:
            send(action)


if __name__ == '__main__':
    main()
