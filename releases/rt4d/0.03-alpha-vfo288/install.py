#!/usr/bin/env python3
"""Check the VFO288 release or install it from the verified VFO286 predecessor."""
from argparse import ArgumentParser
from contextlib import contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time
import zlib

ROOT = Path(__file__).resolve().parent
K1 = ROOT / 'k1'
APP = 'recovery-app.bin'
BANKS = 'banks-five-sim.nor'
SIZE = 243712
SLOT = 18432
SETTINGS = 1179648
HF_BEFORE, HF_AFTER = '0x6F0B20A1', '0xFA3C37A2'

def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)

def digest(data):
    return sha256(data).hexdigest()

def check_assets(root=ROOT):
    for entry in (root / 'SHA256SUMS').read_text().splitlines():
        pin, filename = entry.split('  ', 1)
        file = root / filename
        require(file.resolve().is_relative_to(root) and digest(file.read_bytes()) == pin,
                f'File digest mismatch: {filename}')
    pins = json.loads((root/'firmware/pins.json').read_bytes())
    images = {}
    for name, directory, hf_path in (
        ('target', 'firmware', 'k1/native/speaker.bin'),
        ('predecessor', 'predecessor', 'predecessor/hf-6f0b20a1.bin'),
    ):
        app = (root/directory/APP).read_bytes()
        nor = (root/directory/BANKS).read_bytes()
        hf = (root/hf_path).read_bytes()
        expect = {APP:digest(app),BANKS:digest(nor),'hf/native.bin':digest(hf)}
        require(expect == pins[name], f'{name} image identity')
        require(len(app) == SIZE and app[-SLOT:] == b'\xff'*SLOT, f'{name} application geometry')
        stack, reset = struct.unpack_from('<II',app)
        require(0x20000000 < stack <= 0x2000c000 and stack%8 == 0
                and 0x8002800 <= reset < 0x8039800 and reset&1, f'{name} reset vector')
        require(len(nor) == 106496 and nor[:4] == b'R2B4' and nor[12:17] == bytes([5,4,6,2,127]),
                f'{name} bank geometry')
        require(zlib.crc32(nor[:40]) == struct.unpack_from('<I',nor,40)[0], f'{name} header CRC')
        for i, offset in enumerate(range(4096,len(nor),20480)):
            expected = struct.unpack_from('<I',nor,20+4*i)[0]
            require(zlib.crc32(nor[offset:offset+SLOT]) == expected, f'{name} bank {i} CRC')
        want = HF_AFTER if name == 'target' else HF_BEFORE
        require(len(hf) == 1527808 and f'0x{zlib.crc32(hf)^0xffffffff:08X}' == want,
                f'{name} HF checksum')
        images[name] = (app,nor)
    return images

def permitted_app(live, app, banks):
    return live == app or any(live == app[:-SLOT]+banks[off:off+SLOT]
                              for off in range(4096,len(banks),20480))

def install(port, folder, images):
    import stat
    sys.path.insert(0,str(K1))
    import controller as ctl
    from passive import probe
    from single import enter_single, observe_boot

    device = Path(port)
    identity = device.stat()
    require(device.parent == Path('/dev') and stat.S_ISCHR(identity.st_mode),
            'Select a /dev cable device explicitly')
    require(os.path.samestat(identity,device.resolve().stat()), 'Unexpected device identity')

    def present():
        return device.exists() and os.path.samestat(identity,device.stat())

    def ready():
        require(present(), 'Cable changed')
        state, battery = probe(port)
        require(state == 'ready' and battery > 20 and present(), f'Preflight failed: {state}')
        return battery

    def record(event, **details):
        row = dict(event=event,time=time.strftime('%Y-%m-%dT%H:%M:%SZ',time.gmtime()),**details)
        with (folder/'events.jsonl').open('a') as stream:
            stream.write(json.dumps(row)+'\n')
            stream.flush()
            os.fsync(stream.fileno())
        print(event,flush=True)

    @contextmanager
    def session(mode):
        require(present(), 'Cable changed')
        client = ctl.fk.Updater(port,115200)
        try:
            client.ser.exclusive = True
            client.ser.timeout = .007
            def guard():
                require(present() and client.ser.is_open
                        and os.fstat(client.ser.fileno()).st_rdev == identity.st_rdev,
                        'Cable changed')
            guard()
            enter_single(client,check_present=present,mode=mode)
            yield client,guard
        finally:
            client.close()

    def reboot(client, guard):
        guard()
        client.reboot()
        observe_boot(client,check_present=present,seconds=12)

    def capture(client, guard):
        updater = ctl.geometry(client)
        app = b''.join(client.read(ctl.BASE+i,256) for i in range(0,SIZE,256))
        nor = ctl.nor_read(client)
        client.finish(ctl.BASE,SIZE,zlib.crc32(app))
        settings = ctl.codeplug_image(client,guard)
        require(len(settings) == SETTINGS, 'Short settings read')
        guard()
        return app,nor,updater,settings

    def verify_hf(stage, expected):
        ready()
        path = folder/('check-'+stage)
        shutil.copytree(K1/path.name,path)
        subprocess.run([sys.executable,'-Bu',str(path/'scripts/rx228_verify_once.py'),port],check=True)
        result = json.loads((path/'raw/rx109-result.json').read_bytes())
        require(result['status']=='crc_match' and result['read_only'] and result['verify_replies']==1
                and result['observed_crc']==expected,'Unexpected HF preimage or readback')
        record('hf-'+stage,crc=expected)
        time.sleep(9)

    oldapp, oldnor = images['predecessor']
    app, nor = images['target']
    folder.mkdir(mode=0o700)
    try:
        ready()
        with session('app') as (client,guard):
            try:
                original, original_nor, updater, settings = capture(client,guard)
                for name,data in (('app',original),('nor',original_nor),('updater',updater),('settings',settings)):
                    ctl.save(folder/f'{name}-original.bin',data)
                require(permitted_app(original,oldapp,oldnor) and original_nor==oldnor,
                        'Unsupported predecessor. Expected the VFO286 controller and five banks.')
            finally:
                reboot(client,guard)
        verify_hf('before',HF_BEFORE)
        ready()
        ctl.save(folder/'updater.bin',updater)
        with session('app') as (client,guard):
            def barrier(event, **details):
                if event=='nor-started':
                    if (folder/'codeplug-before.bin').read_bytes()!=settings:
                        reboot(client,guard)
                        raise RuntimeError('Settings changed before erase')
                    record('settings-rechecked')
                record(event,**details)
            ctl.stage(client,dict(app=app,nor=nor,rollbackApp=oldapp,rollbackNor=oldnor),barrier,guard,folder)
        with session('resident') as (client,guard):
            actual, actual_nor, actual_updater, actual_settings = capture(client,guard)
            require(actual==app and actual_nor==nor and actual_updater==updater and actual_settings==settings,
                    'Controller, bank, updater or settings readback mismatch')
            reboot(client,guard)
        record('controller-and-settings-verified')
        ready()
        subprocess.run([sys.executable,'-Bu',str(K1/'native/write-speaker.py'),'--execute',
                        '--confirm-owner-write-release','--port',port,'--log',str(folder/'hf-write.jsonl')],check=True)
        time.sleep(9)
        verify_hf('after',HF_AFTER)
        ready()
        with session('app') as (client,guard):
            try:
                actual, actual_nor, actual_updater, actual_settings = capture(client,guard)
                require(permitted_app(actual,app,nor) and actual_nor==nor and actual_updater==updater
                        and actual_settings==settings,'Final app, bank, updater or settings changed')
            finally:
                reboot(client,guard)
        record('complete',settings_bytes=len(settings),app=digest(actual),banks=digest(nor),hf=HF_AFTER)
    except BaseException as error:
        record('stopped',reason=str(error))
        raise

def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('--port')
    parser.add_argument('--journal',type=Path)
    parser.add_argument('--install-vfo288-from-vfo286',action='store_true')
    args = parser.parse_args()
    require(__debug__, 'Python assertions must be enabled')
    images = check_assets()
    if not args.install_vfo288_from_vfo286:
        print('Verified both image sets. No cable opened.')
        return
    if not args.port or args.journal is None:
        parser.error('install requires --port and a new --journal directory')
    install(args.port,args.journal.resolve(),images)

if __name__=='__main__':
    main()
