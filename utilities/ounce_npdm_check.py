#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Offline check of the loader's NPDM rules against a firmware dump.

Applies the checks the Ounce loader performs on a program (stratosphere/loader:
ldr_meta.cpp ValidateNpdm/ValidateAcid/ValidateAci, ldr_process_creation.cpp
ValidateMeta/GetCreateProcessParameterFlags, ldr_capabilities.cpp TestCapability)
and the service access subset check of sm (ValidateAccessControl) to every
<program id>/exefs/main.npdm below FIRMWARE_DIR. The ACID signature is not
checked (no Switch 2 ACID key is known).

Every program must pass; a failure means the rule does not match Ounce.

Usage: ounce_npdm_check.py FIRMWARE_DIR [-v]
"""

import os
import struct
import sys

SIG = 0x180                      # Ounce ACID signature and modulus size
ACID_SIZE = 2 * SIG + 0x40
ACI_SIZE = 0x40
NPDM_SIZE = 0x80

HOS_19_OR_LATER = True           # firmware 23.0.1


class Fail(Exception):
    pass


def sub(allowed_start, allowed_end, start, size, min_size=0):
    if size < min_size or start < allowed_start or start > allowed_end or start + size > allowed_end:
        raise Fail("invalid meta (subregion 0x%x+0x%x outside 0x%x-0x%x)" % (start, size, allowed_start, allowed_end))


def cap_id(w):
    return ((~w & 0xFFFFFFFF) & -(~w & 0xFFFFFFFF)).bit_length() - 1 if w != 0xFFFFFFFF else 32


def bits(w, lo, n):
    return (w >> lo) & ((1 << n) - 1)


def words(b):
    return list(struct.unpack("<%dI" % (len(b) // 4), b[: len(b) // 4 * 4]))


def first(kacd, cid):
    for w in kacd:
        if cap_id(w) == cid:
            return w
    return None


def test_capabilities(kacd, kac):
    i = 0
    while i < len(kac):
        w = kac[i]
        cid = cap_id(w)
        if cid == 3:    # KernelFlags
            r = first(kacd, 3)
            ok = r is not None
            if ok:
                mx, mn = bits(w, 4, 6), bits(w, 10, 6)
                rmx, rmn = bits(r, 4, 6), bits(r, 10, 6)
                cmin, cmax = bits(w, 16, 8), bits(w, 24, 8)
                rcmin, rcmax = bits(r, 16, 8), bits(r, 24, 8)
                if mn < rmn or mx > rmx or mn > mx:
                    ok = False
                if cmin < rcmin or cmax > rcmax or cmin > cmax:
                    ok = False
            if not ok:
                raise Fail("invalid capability KernelFlags")
        elif cid == 4:  # SyscallMask: same index and same mask word
            if not any(cap_id(r) == 4 and bits(r, 29, 3) == bits(w, 29, 3) and bits(r, 5, 24) == bits(w, 5, 24) for r in kacd):
                raise Fail("invalid capability SyscallMask (index %d)" % bits(w, 29, 3))
        elif cid == 6:  # MapRange: two words
            i += 1
            if i >= len(kac) or not map_range_ok(w, kac[i], kacd):
                raise Fail("invalid capability MapRange")
        elif cid == 7:  # MapPage
            if w not in kacd:
                raise Fail("invalid capability MapPage 0x%x" % (bits(w, 8, 24) << 12))
        elif cid == 10:  # MapRegion
            for sh in (11, 18, 25):
                reg, ro = bits(w, sh, 6), bits(w, sh + 6, 1)
                if reg == 0:
                    continue
                okr = False
                for r in kacd:
                    if cap_id(r) != 10:
                        continue
                    for rs in (11, 18, 25):
                        if bits(r, rs, 6) == reg and (ro or not bits(r, rs + 6, 1)):
                            okr = True
                if not okr:
                    raise Fail("invalid capability MapRegion %d" % reg)
        elif cid == 11:  # InterruptPair
            for sh in (12, 22):
                irq = bits(w, sh, 10)
                okr = False
                for r in kacd:
                    if cap_id(r) != 11:
                        continue
                    a, b = bits(r, 12, 10), bits(r, 22, 10)
                    if (a == 0x3FF and b == 0x3FF) or a == irq or b == irq:
                        okr = True
                        break
                if not okr:
                    raise Fail("invalid capability InterruptPair %d" % irq)
        elif cid in (13, 14):  # ApplicationType, KernelVersion: equal value of the first
            r = first(kacd, cid)
            if r is None or r != w:
                raise Fail("invalid capability %s" % ("ApplicationType" if cid == 13 else "KernelVersion"))
        elif cid == 15:  # HandleTable
            r = first(kacd, 15)
            if r is None or bits(w, 16, 10) > bits(r, 16, 10):
                raise Fail("invalid capability HandleTable")
        elif cid == 16:  # DebugFlags
            flags = bits(w, 17, 3)
            if bin(flags).count("1") > 1:
                raise Fail("invalid capability DebugFlags (more than one flag)")
            r = first(kacd, 16)
            if r is None or (bits(r, 17, 3) & flags) != flags:
                raise Fail("invalid capability DebugFlags")
        elif cid == 32:
            pass
        else:
            raise Fail("unknown capability id %d (0x%08x)" % (cid, w))
        i += 1


def map_range_ok(w, nxt, kacd):
    if cap_id(nxt) != 6:
        return False
    start, size = bits(w, 7, 24), bits(nxt, 7, 24)
    end = start + size
    if size >= 0x100000:
        return False
    i = 0
    while i < len(kacd):
        if cap_id(kacd[i]) == 6:
            r = kacd[i]
            i += 1
            if i >= len(kacd) or cap_id(kacd[i]) != 6:
                return False
            rn = kacd[i]
            rs, rsz = bits(r, 7, 24), bits(rn, 7, 24)
            re = rs + rsz
            if rsz >= 0x100000:
                i += 1
                continue
            if bits(w, 31, 1) == bits(r, 31, 1) and bits(nxt, 31, 1) == bits(rn, 31, 1):
                if rs <= start <= re and end <= re:
                    return True
        i += 1
    return False


def sac_entries(b):
    """Yield (name bytes, is_host, is_wildcard); raise Fail on a truncated entry."""
    o = 0
    while o < len(b):
        n = (b[o] & 7) + 1
        if o + n + 1 > len(b):
            raise Fail("truncated service access control entry")
        name = bytes(b[o + 1:o + 1 + n])
        wild = name[-1:] == b"*"
        yield name, bool(b[o] & 0x80), wild
        o += n + 1


def pad(n):
    return n.ljust(8, b"\0")


def sac_allowed(restr, name, host, wild):
    # sm ValidateAccessControl(restriction, service, is_host, is_wildcard); names are 8 bytes, zero padded.
    for rname, rhost, rwild in restr:
        if rhost != host:
            continue
        if rwild == wild:
            if pad(rname) == pad(name):
                return True
        elif rwild:
            if pad(rname)[:len(rname) - 1] == pad(name)[:len(rname) - 1]:
                return True
    return False


def check(path, verbose):
    d = open(path, "rb").read()
    if len(d) < NPDM_SIZE:
        raise Fail("invalid meta (too small)")
    (magic, sig_gen, _r, flags0, flags1, prio, cpu, _r2, sysres, version, stack, pname, pcode, _r3,
     aci_off, aci_sz, acid_off, acid_sz) = struct.unpack("<II4sBBBB4sIII16s16s48sIIII", d[:NPDM_SIZE])
    if magic != 0x4154454D:
        raise Fail("invalid meta (magic)")
    sub(NPDM_SIZE, len(d), acid_off, acid_sz, ACID_SIZE)
    sub(NPDM_SIZE, len(d), aci_off, aci_sz, ACI_SIZE)

    acid = d[acid_off:acid_off + acid_sz]
    aci = d[aci_off:aci_off + aci_sz]
    (amagic, asize, aver, a209, _ar, aflags, pmin, pmax, fac_o, fac_s, sac_o, sac_s, kac_o, kac_s) = \
        struct.unpack("<II BB2s I QQ IIIIII", acid[2 * SIG:2 * SIG + 0x38])
    if amagic != 0x44494341:
        raise Fail("invalid meta (ACID magic)")
    if not (aflags & 1):
        raise Fail("invalid meta (ACID is not production)")
    if HOS_19_OR_LATER:
        ok = (a209 == 0 and aver == 0) or (a209 == 19 and aver >= 3) or a209 >= 20
        if not ok:
            raise Fail("invalid meta (DescVersion %d / DescVersion2 %d)" % (aver, a209))
    sub(ACID_SIZE, acid_sz, fac_o, fac_s)
    sub(ACID_SIZE, acid_sz, sac_o, sac_s)
    sub(ACID_SIZE, acid_sz, kac_o, kac_s)

    cmagic = struct.unpack_from("<I", aci, 0)[0]
    if cmagic != 0x30494341:
        raise Fail("invalid meta (ACI0 magic)")
    pid = struct.unpack_from("<Q", aci, 0x10)[0]
    cfah_o, cfah_s, csac_o, csac_s, ckac_o, ckac_s = struct.unpack_from("<IIIIII", aci, 0x20)
    sub(ACI_SIZE, aci_sz, cfah_o, cfah_s)
    sub(ACI_SIZE, aci_sz, csac_o, csac_s)
    sub(ACI_SIZE, aci_sz, ckac_o, ckac_s)

    # ValidateMeta: program id range (the loader no longer rewrites the ids), kernel capabilities.
    if not (pmin <= pid <= pmax):
        raise Fail("invalid program id (0x%016x not in 0x%016x-0x%016x)" % (pid, pmin, pmax))
    kacd = words(acid[kac_o:kac_o + kac_s])
    kac = words(aci[ckac_o:ckac_o + ckac_s])
    test_capabilities(kacd, kac)

    # GetCreateProcessParameterFlags: address space and pool partition must be known values.
    space = (flags0 >> 1) & 7
    if space > 4:
        raise Fail("invalid meta (address space %d)" % space)
    pool = (aflags >> 2) & 0xF
    if pool > 3:
        raise Fail("invalid meta (pool partition %d)" % pool)
    if sysres:
        if sysres % 0x200000:
            raise Fail("invalid size (system resource 0x%x not aligned)" % sysres)
        app_type = None
        for w in kac:
            if cap_id(w) == 13:
                app_type = bits(w, 14, 3) & 7
        if space != 3 or app_type not in (1, 2) or sysres > 0x1FE00000:
            raise Fail("invalid meta (system resource 0x%x)" % sysres)

    # sm: every hosted/used service must be allowed by the ACID access control.
    restr = list(sac_entries(acid[sac_o:sac_o + sac_s]))
    for name, host, wild in sac_entries(aci[csac_o:csac_o + csac_s]):
        if not sac_allowed(restr, name, host, wild):
            raise Fail("service access not allowed by ACID: %r%s" % (name, " (host)" if host else ""))
    return {
        "name": pname.split(b"\0")[0].decode("ascii", "replace"), "pid": pid, "aci_pid": pid,
        "descv": (aver, a209), "sigkeygen": sig_gen, "flags0": flags0, "flags1": flags1, "acid_flags": aflags,
    }


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    root = sys.argv[1]
    verbose = "-v" in sys.argv
    n = bad = 0
    keygens = set()
    mism = []
    for t in sorted(os.listdir(root)):
        p = os.path.join(root, t, "exefs", "main.npdm")
        if not os.path.isfile(p):
            continue
        n += 1
        try:
            r = check(p, verbose)
            keygens.add(r["sigkeygen"])
            if int(t, 16) != r["pid"]:
                mism.append((t, r["pid"]))
            if verbose:
                print("ok   %s %-16s descv=%s flags0=%02x flags1=%02x acid=%x keygen=%d" % (
                    t, r["name"], r["descv"], r["flags0"], r["flags1"], r["acid_flags"], r["sigkeygen"]))
        except Fail as e:
            bad += 1
            print("FAIL %s: %s" % (t, e))
    print("%d programs, %d failed; signature key generations seen: %s" % (n, bad, sorted(keygens)))
    for t, pid in mism:
        print("note: directory %s has ACI0 program id 0x%016x" % (t, pid))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
