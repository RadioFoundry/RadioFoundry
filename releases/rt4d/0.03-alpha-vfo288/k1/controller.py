"""Preservation-aware controller writer from the VFO288 engineering install."""
import hashlib, os, struct, zlib
import flash_firmware_k1 as fk

BASE=0x8002800
NOR=0x320000
APP_SIZE=243712
upd='1ad7faec20b2674f5aaa64e7269534e264716a74070c4874ee81e04670ab88d2'

def sha(data):
    return hashlib.sha256(data).hexdigest()

def check(condition, message):
    if not condition:
        raise RuntimeError(message)

def save(path, data):
    with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'wb') as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())
    check(path.read_bytes() == data, 'backup readback mismatch')
def geometry(u):
    info=fk.decode_info(u.transact(fk.T_INFO,b'',tries=1,timeout=2))
    check(info==dict(magic='RT4D',version=1,page=2048,app_base=0x8002800,app_limit=0x803e000,updater_base=0x803e000,updater_size=8192),'unknown controller')
    updater=b''.join(u.read(0x803e000+i,128) for i in range(0,8192,128))
    check(sha(updater)==upd,'unknown updater')
    check(u.transact(7,b'',tries=1,timeout=1)==bytes.fromhex('85201800'),'unknown JEDEC')
    return updater
def nor_read(u,start=0,count=106496):
    check(start>=0 and count>0 and start+count<=106496 and start%256==0 and count%256==0,'NOR region')
    buf=bytearray()
    for off in range(start,start+count,256):
        block=u.transact(8,struct.pack('<IH',0x320000+off,256),tries=2,timeout=1)
        check(len(block)==256,'short NOR read')
        buf.extend(block)
    return bytes(buf)
CODEPLUG_START=0x200000
BANK_END=0x33a000
def codeplug_image(u,guard):
    # EEPROM, reserved gap, and the entire OpenFW flash image. No field decoding.
    image=bytearray()
    for addr in range(CODEPLUG_START,NOR,256):
        guard()
        block=u.transact(8,struct.pack('<IH',addr,256),tries=1,timeout=1.4,raw_len=256)
        check(len(block)==256,'short codeplug read')
        image.extend(block)
        if len(image)%262144==0:print('Codeplug read',len(image),'bytes',flush=True)
    return bytes(image)
def transmit(u,op,body):
    check(len(body)>=4,'missing address')
    addr=struct.unpack_from('<I',body)[0]
    if op==9:
        check(len(body)==4 and NOR<=addr<=BANK_END-4096 and not addr%4096,'outside bank erase area')
    elif op in (10,3):
        lo,hi=(NOR,BANK_END) if op==10 else (BASE,BASE+APP_SIZE)
        check(len(body)==260 and lo<=addr<=hi-256 and not addr%256,'outside firmware page area')
    elif op==2:
        check(len(body)==4 and addr==APP_SIZE,'wrong erase length')

    check(op in (2,3,9,10),'unsupported mutation')
    reply=u.transact(op,body,tries=1,timeout=10 if op==2 else 3,raw_len=1)
    check(reply==b'\0','unacknowledged operation '+str(op))
def check_backup(private, identity, original):
    fd = os.open(private, os.O_RDONLY | os.O_NOFOLLOW)
    with os.fdopen(fd, 'rb') as f:
        stat = os.fstat(fd)
        check(os.path.samestat(identity, stat) and stat.st_nlink == 1 and (stat.st_mode & 0o077) == 0
              and stat.st_size == len(original) and f.read() == original, 'backup changed')


def stage(u,data,record,guard,output):
    app,nor=data['app'],data['nor']
    check(len(app)==APP_SIZE and len(nor)==106496,'geometry')
    guard()
    updater=geometry(u)
    check(updater==(output/'updater.bin').read_bytes(),'updater changed')
    prior=b''.join(u.read(BASE+i,256) for i in range(0,APP_SIZE,256))
    allowed=[data['rollbackApp']]+[data['rollbackApp'][:-18432]+data['rollbackNor'][off:off+18432] for off in range(4096,106496,20480)]
    check(prior in allowed,'unknown running application')
    oldnor=nor_read(u)
    check(oldnor==data['rollbackNor'],'bank preimage mismatch')
    save(output/'live-before.bin',prior)
    save(output/'live-nor.bin',oldnor)
    u.finish(BASE,APP_SIZE,zlib.crc32(prior))
    record('prior-banks-verified')
    check(NOR==0x320000 and BASE==0x8002800 and APP_SIZE==0x3b800,'unexpected map')
    original=codeplug_image(u,guard)
    private=output/'codeplug-before.bin'
    with os.fdopen(os.open(private,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600),'wb') as out:
        out.write(original)
        out.flush()
        os.fsync(out.fileno())
        identity=os.fstat(out.fileno())
    check(private.read_bytes()==original,'codeplug backup failed')
    record('codeplug-backed-up',bytes=len(original),digest=sha(original))
    # Replace only changed sectors and publish the header last.

    pages=0
    check_backup(private, identity, original)
    # No call capable of programming flash precedes this one-shot barrier.
    record('nor-started')
    for index in [*range(1,26),0]:
        off=index*4096
        sector=nor[off:off+4096]
        if sector==data['rollbackNor'][off:off+4096]:continue
        guard()
        transmit(u,9,struct.pack('<I',NOR+off))
        check(nor_read(u,off,4096)==bytes([255])*4096,'sector erase verification')
        for j in range(0,4096,256):
            page=sector[j:j+256]
            if page==b'\xff'*256: continue
            guard()
            transmit(u,10,struct.pack('<I',NOR+off+j)+page)
            pages+=1
        check(nor_read(u,off,4096)==sector,'NOR verify sector '+str(index))
        if index in (5,10,15,20,25,0): print('Verified sector',index,flush=True)
    current=nor_read(u)
    check(current==nor,'whole NOR readback mismatch')
    save(output/'banks-verified.bin',current)
    record('nor-verified',pages=pages,digest=sha(current))
    guard()
    check(updater==geometry(u),'changed identity before update')
    u.finish(BASE,APP_SIZE,zlib.crc32(prior))
    record('app-erase-started')
    guard()
    transmit(u,2,struct.pack('<I',APP_SIZE))
    u.finish(BASE,APP_SIZE,zlib.crc32(bytes([255])*APP_SIZE))
    for off in [*range(256,len(app),256),0]:
        guard()
        part=app[off:off+256]
        if part==bytes([255])*256:continue
        try:
            transmit(u,3,struct.pack('<I',BASE+off)+part)
        except TimeoutError:
            guard()
            block=u.read(BASE+off,256)
            if block!=part:
                check(block==bytes([255])*256,'partial write')
                transmit(u,3,struct.pack('<I',BASE+off)+part)
        if off%32768==0:print('verified progress offset',off,flush=True)
    record('app-written')

