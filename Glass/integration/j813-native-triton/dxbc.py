# SPDX-License-Identifier: MIT
"""Unchanged structural DXBC gate from source-pinned app-local oracle."""
import struct
def require(v, reason):
    if not v: raise ValueError(reason)
def dxbc(b, kind):
    require(32 <= len(b) <= 1048576 and b[:4] == b'DXBC', 'DXBC header')
    version, length, count = struct.unpack_from('<III',b,20)
    require(version == 1 and length == len(b) and 0 < count <= 64 and 32+4*count <= len(b), 'DXBC size/table')
    ranges=[]; shader=[]
    for off in struct.unpack_from('<'+'I'*count,b,32):
        require(off >= 32+4*count and off+8 <= len(b), 'DXBC chunk offset')
        n=struct.unpack_from('<I',b,off+4)[0]; end=off+8+n
        require(end <= len(b) and all(end <= a or off >= z for a,z in ranges), 'DXBC overlapping/truncated chunk')
        ranges.append((off,end))
        if b[off:off+4] in (b'SHDR',b'SHEX'):
            require(n >= 8 and n % 4 == 0, 'DXBC shader length')
            token,words=struct.unpack_from('<II',b,off+8)
            require(token >> 16 == kind and token & 255 == 0x50 and words*4 == n, 'DXBC shader stage/version')
            shader.append(off)
    require(len(shader)==1, 'DXBC exactly one shader')

