# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The image stamp (docs/spec/image-stamp.md): the 32-byte record an installer fills before it writes an image, here
the radio's model. rfoundry, stub/stubtool.py and stub/f4stub.py share it; site/static/js/flasher/stamp.js is its port.

A release's manifest names the record's offset ("stamp"), and its hash covers the blank image: verify the manifest
first, then patch. An image without a manifest (a local build) is searched for the magic, which must appear once.
"""
MAGIC = b"RFoundryStmp"
SIZE = 32
VERSION = 1
MODEL_AT = 16
MODEL_MAX = 15		# characters; the field's last byte is the NUL


class StampError(Exception):
    pass


def valid_model(text):
    return isinstance(text, str) and 0 < len(text) <= MODEL_MAX and all(0x20 <= ord(c) < 0x7F for c in text)


def find(image, manifest=None):
    """The record's offset in image, or None when the image has none (a build from before the stamp). The manifest's
    offset when it names one, else the one place the magic appears"""
    st = (manifest or {}).get("stamp")
    if st:
        off = int(st["offset"])
        if int(st.get("size", SIZE)) != SIZE or image[off:off + len(MAGIC)] != MAGIC:
            raise StampError("the manifest's image stamp at 0x%X holds no stamp record" % off)
        return off
    offs = []
    i = image.find(MAGIC)
    while i >= 0:
        offs.append(i)
        i = image.find(MAGIC, i + 1)
    if len(offs) > 1:
        raise StampError("the image stamp's magic appears %d times: not a RadioFoundry image as built" % len(offs))
    return offs[0] if offs else None


def read(image, off):
    """The stamped model at off, "" when blank or malformed (as the radio reads it)"""
    rec = image[off:off + SIZE]
    if len(rec) != SIZE or rec[len(MAGIC)] != VERSION:
        return ""
    m = rec[MODEL_AT:].split(b"\0", 1)
    if len(m) < 2 or not all(0x20 <= c < 0x7F for c in m[0]):
        return ""
    return m[0].decode("ascii")


def patch(image, model, manifest=None):
    """image with model stamped in (bytes), or image as it is when model is None. Raises StampError for an image with
    no stamp record, or a model the record can't hold"""
    if model is None:
        return image
    if not valid_model(model):
        raise StampError("model %r: the image stamp holds 1 to %d printable ASCII characters" % (model, MODEL_MAX))
    off = find(image, manifest)
    if off is None:
        raise StampError("the image has no image stamp (a build from before it): it can't carry the model %s" % model)
    if image[off + len(MAGIC)] != VERSION:
        raise StampError("the image stamp is version %d; this tool writes version %d"
                         % (image[off + len(MAGIC)], VERSION))
    out = bytearray(image)
    out[off + MODEL_AT:off + SIZE] = model.encode("ascii").ljust(SIZE - MODEL_AT, b"\0")
    return bytes(out)


def choose(stamp, given=None, running=None, identity=None, look=None):
    """(model, why) an installer stamps (docs/spec/image-stamp.md "Installers"), model None for none. stamp: the board's
    registry entry (rfoundry Board.stamp: {"default", "looks", "identity"}, or None: the board stamps nothing). given: a
    model the user named (always wins); running: VERSION model= of the RadioFoundry the install replaces; identity: the
    original firmware's identity answer; look: the look id the user chose (None: the board's own)"""
    if given:
        return given, "given"
    if not stamp:
        return None, None
    if valid_model(running or ""):
        return running, "running"
    if identity in stamp.get("identity", {}):
        return stamp["identity"][identity], "identity"
    if look:
        if look not in stamp["looks"]:
            raise StampError("no look %r (the looks: %s)" % (look, ", ".join(sorted(stamp["looks"]))))
        return stamp["looks"][look], "look"
    return stamp["default"], "default"


def model_arg(stamp, text):
    """A --model argument: a look id or a model, matched without case, gives that model; any other valid text is taken
    as it is"""
    if not text:
        return None
    for k, m in (stamp or {}).get("looks", {}).items():
        if text.lower() in (k.lower(), m.lower()):
            return m
    if stamp and stamp["default"] and text.lower() == stamp["default"].lower():
        return stamp["default"]
    if not valid_model(text):
        raise StampError("--model %r: the image stamp holds 1 to %d printable ASCII characters" % (text, MODEL_MAX))
    return text
