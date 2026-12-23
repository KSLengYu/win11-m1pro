#!/bin/zsh
# SPDX-License-Identifier: MIT
set -euo pipefail

script_dir=${0:A:h}
project_dir=${AURORA_REPO_ROOT:-${script_dir:h:h:h}}
driver_dir=$project_dir/drivers/AuroraUsbBot
out=$project_dir/build/aurora-usb-bot-package
deployment_ready=0
device_descriptor=
configuration_descriptor=

usage() {
    print "usage: ${0:t} [--out DIR] [--deployment-ready]" \
        '[--device-descriptor FILE --configuration-descriptor FILE]'
}

while (( $# )); do
    case $1 in
        --out)
            (( $# >= 2 )) || { usage >&2; exit 2; }
            out=$2
            shift 2
            ;;
        --deployment-ready)
            deployment_ready=1
            shift
            ;;
        --device-descriptor)
            (( $# >= 2 )) || { usage >&2; exit 2; }
            device_descriptor=$2
            shift 2
            ;;
        --configuration-descriptor)
            (( $# >= 2 )) || { usage >&2; exit 2; }
            configuration_descriptor=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            print -u2 "unknown argument: $1"
            usage >&2
            exit 2
            ;;
    esac
done

for required in \
    "$driver_dir/AuroraUsbBot.inx" \
    "$driver_dir/AuroraUsbBot.cdf" \
    "$driver_dir/validate-package.py" \
    "$driver_dir/validate-usb-bot-descriptors.py"; do
    [[ -f $required ]] || { print -u2 "missing input: $required"; exit 2; }
done

if (( deployment_ready )) && \
   [[ -z $device_descriptor || -z $configuration_descriptor ]]; then
    print -u2 -- \
        '--deployment-ready requires --device-descriptor and --configuration-descriptor'
    exit 2
fi
if [[ -n $device_descriptor || -n $configuration_descriptor ]]; then
    [[ -n $device_descriptor && -n $configuration_descriptor ]] || {
        print -u2 'both USB descriptors must be supplied together'
        exit 2
    }
    [[ -f $device_descriptor ]] || {
        print -u2 "missing device descriptor: $device_descriptor"
        exit 2
    }
    [[ -f $configuration_descriptor ]] || {
        print -u2 "missing configuration descriptor: $configuration_descriptor"
        exit 2
    }
fi

mkdir -p "$out"
rm -f \
    "$out/AuroraUsbBot.inf" \
    "$out/AuroraUsbBot.cdf" \
    "$out/AuroraUsbBot.cat" \
    "$out/PACKAGE-STATIC-VALIDATION.json" \
    "$out/DESCRIPTOR-GATE.json" \
    "$out/DESCRIPTOR-GATE-REQUIRED.txt"

sed 's/\$ARCH\$/ARM64/g' "$driver_dir/AuroraUsbBot.inx" \
    > "$out/AuroraUsbBot.inf"
cp "$driver_dir/AuroraUsbBot.cdf" "$out/AuroraUsbBot.cdf"

python3 "$driver_dir/validate-package.py" \
    --inf "$out/AuroraUsbBot.inf" \
    --cdf "$out/AuroraUsbBot.cdf" \
    --package-dir "$out" --json \
    > "$out/PACKAGE-STATIC-VALIDATION.json"

if [[ -n $device_descriptor ]]; then
    python3 "$driver_dir/validate-usb-bot-descriptors.py" \
        --device "$device_descriptor" \
        --configuration "$configuration_descriptor" --json \
        > "$out/DESCRIPTOR-GATE.json"
else
    print -r -- \
        'NOT DEPLOYMENT READY: capture and validate the physical USB descriptors.' \
        > "$out/DESCRIPTOR-GATE-REQUIRED.txt"
fi

if find "$out" -type f -iname '*.sys' -print -quit | grep -q .; then
    print -u2 'refusing package containing a SYS payload'
    exit 3
fi

print "Aurora Silicon USB BOT package: $out"
print '  architecture: ARM64 only'
print -r -- '  match: USB\VID_310E&PID_3930 only'
print '  function driver: inbox USBSTOR_BULK via Include/Needs'
print '  SYS payloads: none'
if [[ -f $out/DESCRIPTOR-GATE.json ]]; then
    print '  descriptor gate: PASS'
else
    print '  descriptor gate: REQUIRED (candidate is not deployment-ready)'
fi
