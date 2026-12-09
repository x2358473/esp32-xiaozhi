#!/usr/bin/env python3
"""把 ESP-IDF app 镜像还原成可被 IDA / objdump 加载的 ELF32(Xtensa) 文件。

用法:
    python rebuild_elf.py <app.bin> <out.elf>

说明:
- ESP-IDF 的 app 镜像 = 8 字节镜像头 + 16 字节扩展头 + N 个段(每段 8 字节头 + 数据)。
- 段头里的 load_addr 就是运行期虚拟地址；本脚本按它生成 PT_LOAD 与 section。
- 不依赖任何第三方库。
"""
import struct
import sys

# 常见段的命名，仅用于让 IDA/objdump 更好看；顺序按镜像中段的实际顺序对应。
SEG_NAMES = ['.drom0', '.dram0.data', '.irom0.text', '.dram0.bss', '.iram0.text', '.rtc']


def parse_segments(data: bytes):
    nseg = data[1]
    off = 24
    segs = []
    for _ in range(nseg):
        load, length = struct.unpack('<II', data[off:off + 8])
        off += 8
        segs.append((load, data[off:off + length], off))
        off += length
    entry = struct.unpack('<I', data[4:8])[0]
    return entry, segs


def build_elf(entry: int, segs) -> bytes:
    names = [SEG_NAMES[i] if i < len(SEG_NAMES) else f'.seg{i}' for i in range(len(segs))]

    shstr = b'\x00' + b'.shstrtab\x00'
    for n in names:
        shstr += n.encode() + b'\x00'

    e_ident = b'\x7fELF' + bytes([1, 1, 1]) + b'\x00' * 9
    phoff, phentsize, phnum, ehsize = 52, 32, len(segs), 52
    data_off = phoff + phentsize * phnum

    blob = bytearray()
    phs = []
    secs = []
    for name, (load, s, _) in zip(names, segs):
        o = data_off + len(blob)
        flags = 0x6 if 'text' in name else 0x3     # text: ALLOC|EXEC, data: WRITE|ALLOC
        phs.append(struct.pack('<IIIIIIII', 1, o, load, load, len(s), len(s), 5, 4))
        secs.append((name, load, o, len(s), flags))
        blob += s

    shstr_off = data_off + len(blob)
    blob += shstr
    shoff = data_off + len(blob)
    shnum = len(secs) + 2
    shstrndx = len(secs) + 1

    elf = bytearray(e_ident)
    elf += struct.pack('<HHIIIIIHHHHHH', 2, 94, 1, entry, phoff, shoff, 0,
                       ehsize, phentsize, phnum, 40, shnum, shstrndx)
    for p in phs:
        elf += p
    elf += blob

    pos = 1
    name_off = {'.shstrtab': pos}
    pos += len('.shstrtab') + 1
    for n in names:
        name_off[n] = pos
        pos += len(n) + 1

    elf += b'\x00' * 40                                   # SHT_NULL
    for name, addr, o, size, flags in secs:
        elf += struct.pack('<IIIIIIIIII', name_off[name], 1, flags, addr, o, size, 0, 0, 1, 0)
    elf += struct.pack('<IIIIIIIIII', name_off['.shstrtab'], 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    return bytes(elf)


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    data = open(sys.argv[1], 'rb').read()
    entry, segs = parse_segments(data)
    out = build_elf(entry, segs)
    open(sys.argv[2], 'wb').write(out)

    print(f'entry = 0x{entry:08x}')
    for i, (load, s, foff) in enumerate(segs):
        name = SEG_NAMES[i] if i < len(SEG_NAMES) else f'.seg{i}'
        print(f'  seg{i} {name:<12} file_off=0x{foff:08x} vma=0x{load:08x} len=0x{len(s):x}')
    print(f'wrote {sys.argv[2]} ({len(out)} bytes)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
