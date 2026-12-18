#!/usr/bin/env bash
# Run inside the gta6-subs-ps5 overlay toolchain. No console access.
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cc="$PS5_PAYLOAD_SDK/bin/prospero-clang"
p=/src/g6/vendor/ps5
flags=(-std=gnu11 -O2 -fno-math-errno -DLPZ_G6 -DFOUR_BUF -DLPZ_LATENCY_TEST '-DLPZ_VERSION="2.0.0"' -I/out -I/src/g6
       -I/src/g6/vendor/protocol -I$p/common -I$p/report -I$p/third_party/hearbridge)
libs=(-lpthread -lSceRegMgr -lSceNotification -lSceNet)
"$cc" "${flags[@]}" /src/boot3/main.c -o boot3.elf "${libs[@]}"
clang -O2 -std=c11 "$p/common/gen_lut.c" -lm -o gen_lut
./gen_lut > hdr_lut.h
source "$p/overlay/blend_kernel.inc.sh"
(set +o pipefail; build_blend_kernel /out)
objects=()
for unit in "$p"/report/{net,game,util,radio,waves,audio}.c "$p"/common/{layer,ovl_layer}.c \
    "$p"/third_party/hearbridge/{avcap2,creds}.c; do
    obj="$(basename "$unit" .c).o"
    "$cc" "${flags[@]}" -Wall -Wextra -c "$unit" -o "$obj"
    objects+=("$obj")
done
report=("$p/report/main.c" /src/g6/producer.c "${objects[@]}")
"$cc" "${flags[@]}" "${report[@]}" -o g6-report-lpz.elf "${libs[@]}"
# every kernel_* entry point the engine calls goes through one lock (krw_lock.c): the SDK primitive is not thread safe
krw_wrap=()
for fn in proc_copyin proc_copyout copyin copyout proc_getlong proc_getint mprotect get_vmem_protection get_proc \
    get_fw_version dynlib_handle dynlib_dlsym dynlib_resolve dynlib_mapbase_addr get_ucred_authid set_ucred_authid \
    get_ucred_caps set_ucred_caps; do krw_wrap+=("-Wl,--wrap=kernel_$fn"); done
for mode in split embedded; do
    extra=()
    if [[ $mode == embedded ]]; then extra=(-DG6_EMBEDDED "${report[@]}" /src/g6/krw_lock.c "${krw_wrap[@]}"); fi
    "$cc" "${flags[@]}" -DAUTO -DNO_LSFG -DMODE=2 /src/mihawk/{main,weights}.c /src/g6/client.c \
        "${extra[@]}" -o "engine-$mode.elf" "${libs[@]}"
    "$cc" "${flags[@]}" -DBOOT3_ELF=/out/boot3.elf -DMIHAWK_ELF="/out/engine-$mode.elf" \
        /src/auto/main.c -o "$mode.tmp" "${libs[@]}"
done
python3 - <<'PY'
from pathlib import Path
import hashlib, subprocess
def dependencies(f):
    tags=subprocess.check_output(['llvm-readelf','-d', f], text=True)
    return [line.split('[')[-1] for line in tags.splitlines() if '(NEEDED)' in line]
assert dependencies('engine-split.elf') == dependencies('engine-embedded.elf')
report=Path('g6-report-lpz.elf').read_bytes()
assert b'G6SP' in report and b'loadpayload:' not in report and b'pool: already' not in report
for mode, name in [('split','lpz-split.elf'),('embedded','lpz_framegen.elf')]:
    b=Path(mode+'.tmp').read_bytes()
    for f in ['boot3.elf','engine-'+mode+'.elf']:
        child=Path(f).read_bytes()
        assert child.startswith(b'\x7fELF') and b.count(child)==1, f
    assert all(x not in b for x in [b'g6-overlay.elf',b'loadpayload:',b'pool: already'])
    assert b.startswith(b'\x7fELF') and b'/data/gta6-subs-ps5/server.txt' in b
    assert (b'G6SP' in b) == (mode=='embedded')
    print(name,len(b),'bytes, SHA256',hashlib.sha256(b).hexdigest())
    Path(mode+'.tmp').replace(name)
names = ['lpz-split.elf', 'g6-report-lpz.elf', 'lpz_framegen.elf']
Path('SHA256SUMS').write_text(''.join(hashlib.sha256(Path(f).read_bytes()).hexdigest() + '  ' + f + '\n' for f in names))
PY
