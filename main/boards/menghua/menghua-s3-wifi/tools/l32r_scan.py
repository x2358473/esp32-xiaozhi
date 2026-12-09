#!/usr/bin/env python3
"""在厂商固件里扫描「代码引用了哪些 rodata 字符串」，用于定位板级函数。

用法:
    python l32r_scan.py <app.bin> <字符串地址> [字符串地址 ...]

实现:
- 解析 ESP-IDF app 镜像的段表（VMA 已知）。
- 在 .irom0.text / .iram0.text 里逐字节尝试解码 Xtensa 的 L32R 指令
  （3 字节，op0=0x1），算出它读取的字面量地址，再把字面量内容与目标地址比对。

已知局限（重要）:
- 只能命中「字面量里直接存着目标地址」的情况。
- 若编译器把相邻常量合并成「基址 + addi 小偏移」，本脚本会漏。
  本仓库对 power_manager.h 的扫描就遇到了这种情形：
  代码在 0x420195c3 先 l32r 到字面量 0x42002040（值 0x3c1eaa28），
  再用 addi +0x28 得到 0x3c1eaa50（"./firmware/00-menghua-s3/power_manager.h"）。
  脚本已把「±130 字节内的近邻字面量」一并纳入匹配，可覆盖大部分 addi 偏移写法。
- 这不是完整反汇编器；要做可靠交叉引用请用 IDA（原生支持 Xtensa）。
"""
import struct
import sys


def parse_segments(data: bytes):
    nseg = data[1]
    off = 24
    segs = {}
    for _ in range(nseg):
        load, length = struct.unpack('<II', data[off:off + 8])
        off += 8
        segs[load] = data[off:off + length]
        off += length
    return segs


def read4(segs, addr):
    for base, seg in segs.items():
        if base <= addr < base + len(seg):
            o = addr - base
            if o + 4 <= len(seg):
                return struct.unpack('<I', seg[o:o + 4])[0]
    return None


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    data = open(sys.argv[1], 'rb').read()
    segs = parse_segments(data)
    targets = [int(x, 16) for x in sys.argv[2:]]

    # 收集「值落在目标 ±130 内」的字面量槽位
    slots = {}
    for base, seg in segs.items():
        for i in range(0, len(seg) - 4, 4):
            v = struct.unpack('<I', seg[i:i + 4])[0]
            for t in targets:
                if abs(v - t) <= 130:
                    slots[base + i] = (t, v - t)

    hits = {t: [] for t in targets}
    code_regions = [(0x42000020, segs.get(0x42000020)), (0x40378000, segs.get(0x40378000))]
    for base, code in code_regions:
        if not code:
            continue
        for o in range(0, len(code) - 3):
            w = code[o] | (code[o + 1] << 8) | (code[o + 2] << 16)
            if (w & 0xF) != 1:          # L32R opcode
                continue
            pc = base + o
            disp = (w >> 8) & 0xFFFF
            if disp & 0x8000:
                disp -= 0x10000
            lit = ((pc + 3) & ~3) + disp * 4
            if lit in slots:
                t, delta = slots[lit]
                hits[t].append((hex(pc), hex(lit), delta))

    for t in targets:
        print(f'0x{t:08x}: {len(hits[t])} refs')
        for pc, lit, delta in hits[t][:20]:
            print(f'   pc={pc} literal={lit} value_offset={delta:+d}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
