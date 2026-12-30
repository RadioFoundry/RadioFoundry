"""RadioFoundry RT-4D v0.01 (alpha) — offline HF6853 patcher. No device access."""
import hashlib, json, sys, zlib
from pathlib import Path

def sha(data):
    return hashlib.sha256(data).hexdigest()

def apply(path):
    original = path.read_bytes()
    profiles = json.loads(Path(__file__).with_name("patches.json").read_text(encoding="utf-8"))
    profile = profiles.get(sha(original))
    if not profile or len(original) != 1527808:
        raise ValueError("Unknown or already patched input. Use the matching unmodified Radtel .24 or .32 application file.")
    data = bytearray(original)
    for start, delta in profile["xor"]:
        for i, mask in enumerate(bytes.fromhex(delta), start):
            data[i] ^= mask
    if sha(data) != profile["sha256"] or f"{~zlib.crc32(data)&0xffffffff:08X}" != profile["jamcrc"]:
        raise ValueError("Output check failed. No file was written.")
    out = path.with_name("RT4D-v0.01-alpha-HF6853-" + profile["version"] + ".bin")
    with out.open("xb") as f:
        f.write(data)
    if out.read_bytes() != data:
        raise OSError("Disk readback mismatch. Do not use this output.")
    print("RadioFoundry RT-4D v0.01 (alpha)\nVerified local file",out)
    print("SHA-256",sha(data),"JAMCRC",profile["jamcrc"])
    print("No radio was accessed. Confirm the radio's modem version independently.")
if __name__ == "__main__":
    try:
        if len(sys.argv)>2:
            raise ValueError("Supply one original firmware file.")
        apply(Path(sys.argv[1] if len(sys.argv)==2 else input("Original Radtel modem .bin file? ").strip().strip('"')).expanduser())
    except (ValueError,OSError,IndexError,KeyError,EOFError) as error:
        sys.exit(str(error))
