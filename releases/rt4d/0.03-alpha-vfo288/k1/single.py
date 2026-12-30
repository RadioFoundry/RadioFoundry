"""One injected Updater, one serial owner. No import-time I/O and no auto-reboot."""
from time import monotonic, sleep
INFO=bytes.fromhex("52543444010000080028000800e0030800e0030800200000")

class Refused(ValueError):
    pass

def require(ok,reason):
    if not ok:
        raise Refused(reason)


_MARKER=b"\r\n#K1\r\n"
_ENTRY=b"\xc0\x0bAT32\xc0"

def _guard(client,ser,check_present):
    require(client.ser is ser and ser.is_open and check_present() is True,"connection changed")

def _discard(client,ser):
    client.buf.clear()
    ser.reset_input_buffer()

def enter_single(client,*,check_present,mode):
    """Known app or known powered updater only. Do not probe an unknown session."""
    require(mode in ("app","resident"),"unknown mode")
    ser=client.ser
    _guard(client,ser,check_present)
    require(ser.baudrate==115200,"unexpected starting baud")
    _discard(client,ser)
    if mode=="app":
        # Historical K1 wake on the same native serial handle. No constructor inside.
        ser.baudrate=9600
        try:
            _guard(client,ser,check_present)
            require(ser.write(b"\x55"*32)==32,"short wake")
            ser.flush()
            sleep(.080)
        finally:
            ser.baudrate=115200
        _guard(client,ser,check_present)
        _discard(client,ser)
        require(ser.write(_ENTRY)==len(_ENTRY),"short updater entry")
        ser.flush()
        sleep(.150)
    _guard(client,ser,check_present)
    info=client.transact(1,b"",tries=1,timeout=1.,raw_len=24)
    _guard(client,ser,check_present)
    require(info==INFO,"K1 INFO mismatch")
    return client

def open_single(factory,port,*,check_present,mode="app"):
    """factory is an existing Updater constructor. The returned client belongs to the caller."""
    require(mode in ("app","resident") and check_present() is True,"unavailable")
    client=factory(port,115200)
    try:
        return enter_single(client,check_present=check_present,mode=mode)
    except BaseException:
        client.close()
        raise

def observe_boot(client,*,check_present,seconds=10):
    """Immediately after an acknowledged reboot, discard stale bytes and listen only.

    Evidence of a running app host task, not application identity or boot qualification.
    """
    ser=client.ser
    _guard(client,ser,check_present)
    require(ser.baudrate==115200 and 0<seconds<=30 and
            ser.timeout is not None and 0<ser.timeout<=.25,"unbounded observation")
    _discard(client,ser)
    start=monotonic()
    first=None
    buf=bytearray()
    while monotonic()-start<seconds:
        _guard(client,ser,check_present)
        data=ser.read(64)
        _guard(client,ser,check_present)
        now=monotonic()-start
        if now>=seconds:
            break
        buf.extend(data)
        while _MARKER in buf:
            del buf[:buf.index(_MARKER)+len(_MARKER)]
            if first is not None and 1.5<=now-first<=3.0:
                return (first,now)
            first=now
        del buf[:-len(_MARKER)+1]
    raise TimeoutError("no two fresh K1 app heartbeats")
