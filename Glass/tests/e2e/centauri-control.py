#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay the production Wi-Fi control utility (status|scan|disconnect) through its
Windows entry point with bounded Win32 substitutes. No radio, driver or Windows runtime.

Failure model, one case or fixture assertion per line:
- A retired action (connect, connect --stdin) or any other word reaches the device
  instead of printing the usage and exiting 2: connect, connect-stdin, invalid-action.
- Wrong arity is accepted: no-arguments, extra-argument.
- The retired connect (0xa12) or key-staging (0xa14) control, or any control input
  buffer, is issued: DeviceIoControl assertion in centauri-control-host.c, every case.
- Interface lookup chooses one of several interfaces, opens nothing silently, or loses
  the Win32 error: no-interface, two-interfaces, open-failure.
- cfgmgr32 comes from outside System32, or the module or device handle leaks:
  LoadLibraryExW/FreeLibrary/CloseHandle assertions at ExitProcess, every case.
- A reply with the retired ABI 1 is accepted: wrong-abi (scan), status-wrong-abi.
- A malformed scan is printed: bad-count, bad-ssid, short-reply.
- A failed driver request or failed console output exits 0: driver-failure,
  output-failure; partial console writes truncate the listing: partial-output.
- Fields are misprinted: status, scan, open-network (exact output).
"""
import argparse, hashlib, json, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
USAGE = 'Usage: CentauriWifiControl status|scan|disconnect\n'
SCAN = '0: TestNet bssid=021122334455 channel=6 signal=-42 WPA2/CCMP=yes\n'
STATUS = 'ready=1 connected=0 faulted=0 last=0xc0000185 TX=3/2 failed=1 RX=4 dropped=5\n'
OPENED = dict(loads=1, lookups=1, opens=1, closes=1)
REFUSED = dict(loads=0, lookups=0, opens=0, closes=0, ioctls='none')


def case(name, argv, code, text, **counts):
    return dict(case=name, argv=argv, exit=code, output=text, **counts)


CASES = [
    case('status', ['status'], 0, STATUS, ioctls='status', **OPENED),
    case('scan', ['scan'], 0, SCAN, ioctls='scan', **OPENED),
    case('open-network', ['scan'], 0, SCAN.replace('=yes', '=no'), ioctls='scan', **OPENED),
    case('partial-output', ['scan'], 0, SCAN, ioctls='scan', **OPENED),
    case('disconnect', ['disconnect'], 0, '', ioctls='disconnect', **OPENED),
    case('connect', ['connect'], 2, USAGE, **REFUSED),
    case('connect-stdin', ['connect', '--stdin'], 2, USAGE, **REFUSED),
    case('invalid-action', ['invalid'], 2, USAGE, **REFUSED),
    case('no-arguments', [], 2, USAGE, **REFUSED),
    case('extra-argument', ['status', 'extra'], 2, USAGE, **REFUSED),
    case('open-failure', ['status'], 1, 'Cannot open the driver: Win32 error 5\n',
         loads=1, lookups=1, opens=1, closes=0, ioctls='none'),
    case('no-interface', ['status'], 1, 'Cannot open the driver: Win32 error 2\n',
         loads=1, lookups=0, opens=0, closes=0, ioctls='none'),
    case('two-interfaces', ['scan'], 1, 'Cannot open the driver: Win32 error 68\n',
         loads=1, lookups=1, opens=0, closes=0, ioctls='none'),
    case('wrong-abi', ['scan'], 1, '', ioctls='scan', **OPENED),
    case('status-wrong-abi', ['status'], 1, '', ioctls='status', **OPENED),
    case('bad-count', ['scan'], 1, '', ioctls='scan', **OPENED),
    case('bad-ssid', ['scan'], 1, '', ioctls='scan', **OPENED),
    case('short-reply', ['scan'], 1, 'Unexpected driver reply size\n', ioctls='scan', **OPENED),
    case('driver-failure', ['disconnect'], 1, 'Driver request failed: Win32 error 31\n',
         ioctls='disconnect', **OPENED),
    case('output-failure', ['status'], 1, '', ioctls='status', **OPENED),
]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out', type=Path, required=True)
    out = p.parse_args().out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    inc = out / 'include'
    inc.mkdir()
    header = ROOT / 'tests/e2e/centauri-control-host.h'
    # No bcrypt.h shim: the utility must not include it.
    shims = ['windows.h', 'winioctl.h', 'shellapi.h']
    for name in shims:
        (inc / name).write_text('#include "' + str(header) + '"\n')
    source = ROOT / 'drivers/AppleCentauriWifi/CentauriWifiControl.c'
    fixture = ROOT / 'tests/e2e/centauri-control-host.c'
    flags = ['clang', '-std=c17', '-Wall', '-Wextra', '-Werror', '-g',
             '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(inc)]
    replay = out / 'control-replay'
    commands = [flags + ['-Dmain=CentauriControlMain', '-c', str(source), '-o', str(out / 'control.o')],
                flags + [str(fixture), str(out / 'control.o'), '-o', str(replay)]]
    for number, command in enumerate(commands):
        r = subprocess.run(command, capture_output=True, text=True)
        (out / f'compile-{number}.log').write_text(r.stdout + r.stderr)
        if r.returncode:
            raise RuntimeError(r.stderr)
    rows = []
    for expected in CASES:
        name = expected['case']
        r = subprocess.run([str(replay), name, *expected['argv']], capture_output=True, text=True, timeout=10)
        log = out / (name + '.log')
        log.write_text(r.stdout + r.stderr)
        if r.returncode or r.stderr:
            raise RuntimeError(f'{name}: fixture failed; see {log}')
        text, _, result = r.stdout.rpartition('RESULT ')
        fields = dict(item.split('=', 1) for item in result.split())
        actual = dict(exit=int(fields['exit']), output=text, ioctls=fields['ioctls'],
                      **{k: int(fields[k]) for k in ('loads', 'lookups', 'opens', 'closes')})
        wrong = {k: (expected[k], actual[k]) for k in actual if expected[k] != actual[k]}
        if fields.get('scenario') != name or wrong:
            raise RuntimeError(f'{name}: expected/actual {wrong}; see {log}')
        rows.append({'case': name, 'argv': expected['argv'], 'exit_code': actual['exit'],
                     'ioctls': actual['ioctls'], 'log_sha256': sha(log)})
    files = [source, ROOT / 'drivers/AppleCentauriWifi/CentauriWifiIoctl.h', fixture, header, Path(__file__)]
    result = {'result': 'passed', 'hardware_accessed': False,
              'scope': 'production CentauriWifiControl.c through CentauriWifiControlEntry; '
                       'Win32/cfgmgr32/driver substituted, no radio or Windows runtime claim',
              'contract': {'accepted_actions': ['status', 'scan', 'disconnect'], 'usage_exit_code': 2,
                           'usage': USAGE, 'retired_ioctl_functions_refused': ['0xa12', '0xa14'],
                           'header_shims': shims},
              'commands': commands, 'executable_sha256': sha(replay),
              'sources': {str(x.relative_to(ROOT)): sha(x) for x in files}, 'cases': rows}
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({'result': 'passed', 'cases': len(rows), 'receipt': str(out / 'result.json')}))


if __name__ == '__main__':
    main()
