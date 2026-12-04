#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Build the RadioFoundry CJK Plus external glyph pack, no device I/O.
Requires Pillow and fontTools, and the original RadioFoundry tools/cjkfont.py.
Font input must be a licensed Noto Sans CJK SC face (OFL-1.1).
"""
import argparse, collections, hashlib, importlib.util, json, pathlib, re, struct, zlib
BASE=0xFEA000
LIMIT=0x16000
FIRST=0x4e
PAGES=0x9f-FIRST+1
MAGIC=b'CJKPLUS1'
EXTRA='热点盒子好友一二组石岐五桂山火炬南朗小榄坦背东凤阜沙古镇黄圃大涌横栏三角荷塘江门中继全球回声测试广东通联'

def crc8(data):
    c=0
    for b in data:
        c^=b
        for _ in range(8): c=((c<<1)^ (7 if c&128 else 0))&255
    return c

def pack(glyphs):
    rows={cp:struct.unpack('>16H',b) for cp,b in glyphs.items()}
    counts=collections.Counter(r for rs in rows.values() for i,r in enumerate(rs) if r and (not i or r!=rs[i-1]))
    dictionary=[r for r,_ in counts.most_common(256)]
    dictionary += [0]*(256-len(dictionary))
    di={r:i for i,r in enumerate(dictionary)}
    db=struct.pack('>256H',*dictionary)
    records={}
    for cp, rs in rows.items():
        mask=0; payload=bytearray(); prev=0
        for i,r in enumerate(rs):
            if not r: mode=0
            elif r==prev: mode=1
            elif r in di: mode=2; payload.append(di[r])
            else: mode=3; payload+=struct.pack('>H',r)
            mask|=mode<<(i*2); prev=r
        records[cp]=struct.pack('<I',mask)+payload+bytes([crc8(struct.pack('<H',cp)+glyphs[cp])])
    dirs=bytearray(); idx=bytearray(); data=bytearray()
    for page in range(FIRST,FIRST+PAGES):
        keys=[cp for cp in sorted(records) if cp>>8==page]
        start=len(data)
        dirs+=struct.pack('<HHI',len(idx)//3,len(keys),start)
        for cp in keys:
            idx+=struct.pack('<BH',cp&255,len(data)-start)
            data+=records[cp]
    assert len(idx)//3==len(glyphs)
    dataoff=32+len(dirs)+len(idx)
    payload=dirs+idx+data
    header=struct.pack('<8sIIIIII',MAGIC,32+len(payload),len(glyphs),PAGES,dataoff,zlib.crc32(payload)&0xffffffff,zlib.crc32(db)&0xffffffff)
    image=header+payload
    if len(image)>LIMIT: raise ValueError(f'Pack exceeds {LIMIT} bytes: {len(image)}')
    return image,db

def unpack(image,db,cp):
    magic,size,count,pages,dataoff,crc,dcrc=struct.unpack_from('<8sIIIIII',image)
    if magic!=MAGIC or size!=len(image) or pages!=PAGES or zlib.crc32(image[32:])&0xffffffff!=crc or zlib.crc32(db)&0xffffffff!=dcrc: raise ValueError('invalid image')
    page=(cp>>8)-FIRST
    if not 0<=page<PAGES: return None
    first,n,rel=struct.unpack_from('<HHI',image,32+page*8)
    for i in range(first,first+n):
        low,off=struct.unpack_from('<BH',image,32+PAGES*8+3*i)
        if low!=cp&255: continue
        pos=dataoff+rel+off
        mask=struct.unpack_from('<I',image,pos)[0]; pos+=4
        out=bytearray(); prev=b'\0\0'
        for row in range(16):
            mode=(mask>>(row*2))&3
            if mode==0: r=b'\0\0'
            elif mode==1: r=prev
            elif mode==2: j=image[pos];pos+=1;r=db[j*2:j*2+2]
            else: r=image[pos:pos+2];pos+=2
            out+=r;prev=r
        if image[pos]!=crc8(struct.pack('<H',cp)+out): raise ValueError('glyph CRC mismatch')
        return bytes(out)
    return None

def main():
    ap=argparse.ArgumentParser(__doc__);ap.add_argument('--source',type=pathlib.Path,required=True);ap.add_argument('--font',type=pathlib.Path,required=True);ap.add_argument('--font-index',type=int,default=0);ap.add_argument('--output',type=pathlib.Path,required=True);a=ap.parse_args()
    if hashlib.sha256(a.font.read_bytes()).hexdigest() != '763146584cf0710223441356b4395e279021b0806c196614377a7a0174ae074a':
        raise ValueError("Use the exact Noto Sans SC font recorded by the built-in glyph table")
    from fontTools.ttLib import TTFont
    spec=importlib.util.spec_from_file_location('cjkfont',a.source/'tools/cjkfont.py'); c=importlib.util.module_from_spec(spec);spec.loader.exec_module(c)
    text=(a.source/'core/ui/cjk_font_data.c').read_text();base={int(x,16) for x in re.findall(r'0x[0-9a-fA-F]+',text.split('const uint16_t cjk_font_cp[] = {')[1].split('};')[0])}
    chars=sorted((c.gb2312_level1()|set(EXTRA))-{chr(cp) for cp in base})
    f=c.load_font(str(a.font),32,400,a.font_index);print('Font:',f.getname(),flush=True)
    if 'SC' not in f.getname()[0]: raise ValueError('Use the Simplified Chinese SC face')
    cmap=TTFont(str(a.font),fontNumber=a.font_index).getBestCmap();window=c.em_box(f,32);glyphs={}
    for i,ch in enumerate(chars,1):
        if ord(ch) not in cmap: raise ValueError('Missing glyph: '+ch)
        b=b''.join(c.to_rows(c.rasterize(f,ch,window,100)))
        if not any(b):raise ValueError('Empty glyph: '+ch)
        glyphs[ord(ch)]=b
        if i%250==0 or i==len(chars):print(f'[RASTER] {i}/{len(chars)}',flush=True)
    image,db=pack(glyphs)
    print('[VERIFY] Decoding every glyph...',flush=True)
    for i,(cp,b) in enumerate(glyphs.items(),1):
        if unpack(image,db,cp)!=b:raise ValueError(f'Decode mismatch: U+{cp:04X}')
        if i%500==0 or i==len(glyphs):print(f'[VERIFY] {i}/{len(glyphs)}',flush=True)
    for cp in base:
        if unpack(image,db,cp) is not None: raise ValueError('Unexpected duplicate')
    # output is intended only for the matched development firmware, not official flasher input.
    a.output.mkdir(parents=True,exist_ok=True)
    (a.output/'cjk-extension.bin').write_bytes(image+b'\xff'*(LIMIT-len(image)))
    header = "// SPDX-License-Identifier: OFL-1.1\n// SPDX-FileCopyrightText: 2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'.\n// Generated from the same Noto Sans SC face as cjk_font_data.c; see LICENSES/OFL-1.1.txt.\n" + '/* Generated CJK row dictionary; derived from Noto Sans CJK SC (OFL-1.1). */\nstatic const uint16_t cjk_ext_rows[256] = {\n'+''.join('    '+', '.join(f'0x{v:04x}u' for v in struct.unpack_from('>8H',db,i))+',\n' for i in range(0,len(db),16))+'};\n'
    header += '\nstatic const uint8_t cjk_ext_header[32] = {\n    ' + ', '.join(f'0x{v:02x}u' for v in image[:32]) + '\n};\n'
    (a.output/'cjk-row-dict.h').write_text(header)
    report=dict(base_glyphs=len(base),extension_glyphs=len(glyphs),total_glyphs=len(base)+len(glyphs),pack_bytes=len(image),reserved_bytes=LIMIT,remaining_bytes=LIMIT-len(image),address=hex(BASE),sha256=hashlib.sha256(image).hexdigest(),dictionary_crc32=f'{zlib.crc32(db)&0xffffffff:08x}',font_name=f.getname(),font_sha256=hashlib.sha256(a.font.read_bytes()).hexdigest(),roundtrip='PASS',missing_extra=''.join(ch for ch in EXTRA if ord(ch) not in base and ord(ch) not in glyphs))
    (a.output/'cjk-pack-report.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(report,ensure_ascii=False,indent=2),flush=True)
if __name__=='__main__':main()
