"""Source MDL (studiohdr, version 44-49) 只读解析。

只抽「切枪动画」需要的字段：
  - 模型包围盒高度（view_bbmax.z - view_bbmin.z）
  - 每个 sequence 的 activity 名 / 标签 / 帧数 / 帧率（fps）
  - 首帧至末帧跨距时长 sec = (numframes - 1) / fps

不是完整 MDL 解析器：骨骼、动画曲线、顶点数据一律不读。
"""
from __future__ import annotations

import struct

IDST = 0x54534449

# studiohdr_t 头部（version 44..49）
#  0 id, 4 version, 8 checksum, 12 name[64], 76 length,
#  80 eyepos, 92 illumpos, 104 hull_min, 116 hull_max, 128 view_bbmin, 140 view_bbmax,
#  152 flags, 156 numbones, 160 boneindex, 164 numbonecontrollers, 168 bonecontrollerindex,
#  172 numhitboxsets, 176 hitboxsetindex, 180 numlocalanim, 184 localanimindex,
#  188 numlocalseq, 192 localseqindex, ...
_OFF_VIEW_BBMIN = 128
_OFF_VIEW_BBMAX = 140
_OFF_COUNTS = 152

# mstudioseqdesc_t（212 字节）
_SEQ_SZLABEL = 4
_SEQ_SZACTIVITY = 8
_SEQ_FLAGS = 12
_SEQ_ACTIVITY = 16
_SEQ_BBMIN = 32
_SEQ_BBMAX = 44
_SEQ_NUMBLENDS = 56
_SEQ_ANIMINDEX = 60
_SEQ_SIZE = 212

# mstudioanimdesc_t（100 字节）
_ANIM_SZNAME = 4
_ANIM_FPS = 8
_ANIM_NUMFRAMES = 16
_ANIM_SIZE = 100


def _cstr(buf: bytes, off: int) -> str:
    end = buf.find(b'\0', off)
    if end < 0:
        return ''
    return buf[off:end].decode('latin-1', errors='replace')


class Mdl:
    def __init__(self, data: bytes):
        self.data = data
        ident, version = struct.unpack_from('<ii', data, 0)
        if ident != IDST:
            raise ValueError('not an IDST model')
        self.version = version
        self.name = _cstr(data, 12)
        self.length = struct.unpack_from('<i', data, 76)[0]
        self.view_bbmin = struct.unpack_from('<3f', data, _OFF_VIEW_BBMIN)
        self.view_bbmax = struct.unpack_from('<3f', data, _OFF_VIEW_BBMAX)

        p = _OFF_COUNTS
        self.flags = struct.unpack_from('<i', data, p)[0]; p += 4
        self.numbones = struct.unpack_from('<i', data, p)[0]; p += 4
        self.boneindex = struct.unpack_from('<i', data, p)[0]; p += 4
        self.numbonecontrollers = struct.unpack_from('<i', data, p)[0]; p += 4
        self.bonecontrollerindex = struct.unpack_from('<i', data, p)[0]; p += 4
        self.numhitboxsets = struct.unpack_from('<i', data, p)[0]; p += 4
        self.hitboxsetindex = struct.unpack_from('<i', data, p)[0]; p += 4
        self.numlocalanim = struct.unpack_from('<i', data, p)[0]; p += 4
        self.localanimindex = struct.unpack_from('<i', data, p)[0]; p += 4
        self.numlocalseq = struct.unpack_from('<i', data, p)[0]; p += 4
        self.localseqindex = struct.unpack_from('<i', data, p)[0]; p += 4

    @property
    def height(self) -> float:
        return self.view_bbmax[2] - self.view_bbmin[2]

    def _anim(self, index: int):
        base = self.localanimindex + index * _ANIM_SIZE
        fps = struct.unpack_from('<f', self.data, base + _ANIM_FPS)[0]
        numframes = struct.unpack_from('<i', self.data, base + _ANIM_NUMFRAMES)[0]
        return fps, numframes

    def sequences(self):
        """返回每个 sequence 的 {label, activity, flags, numblends, fps, numframes, sec, bbheight}。"""
        out = []
        for i in range(self.numlocalseq):
            base = self.localseqindex + i * _SEQ_SIZE
            if base + _SEQ_SIZE > len(self.data):
                break
            szlabel = struct.unpack_from('<i', self.data, base + _SEQ_SZLABEL)[0]
            szact = struct.unpack_from('<i', self.data, base + _SEQ_SZACTIVITY)[0]
            flags = struct.unpack_from('<i', self.data, base + _SEQ_FLAGS)[0]
            activity = struct.unpack_from('<i', self.data, base + _SEQ_ACTIVITY)[0]
            bbmin = struct.unpack_from('<3f', self.data, base + _SEQ_BBMIN)
            bbmax = struct.unpack_from('<3f', self.data, base + _SEQ_BBMAX)
            numblends = struct.unpack_from('<i', self.data, base + _SEQ_NUMBLENDS)[0]
            animindex = struct.unpack_from('<i', self.data, base + _SEQ_ANIMINDEX)[0]
            label = _cstr(self.data, base + szlabel) if szlabel else ''
            actname = _cstr(self.data, base + szact) if szact else ''
            fps = 0.0
            numframes = 0
            # animindex 是「相对 base 的偏移」，指向 int16 索引数组；-1 表示反向播放。
            arr = base + animindex
            for b in range(min(max(numblends, 0), 8)):
                pos = arr + b * 2
                if pos + 2 > len(self.data):
                    break
                idx = struct.unpack_from('<h', self.data, pos)[0]
                if idx < 0 or idx >= self.numlocalanim:
                    continue
                f, n = self._anim(idx)
                if n > 0:
                    fps, numframes = f, n
                    break
            out.append({
                'label': label,
                'activity': actname,
                'flags': flags,
                'numblends': numblends,
                'fps': round(fps, 4),
                'numframes': numframes,
                'sec': round((numframes - 1) / fps, 4) if fps > 0 and numframes > 0 else 0.0,
                'bbheight': round(bbmax[2] - bbmin[2], 4),
                'seq_bbheight': round(bbmax[2] - bbmin[2], 4),
            })
        return out
