#!/usr/bin/env python3
"""Host check of the emulated key engine (libstratosphere spl_ounce_key_engine) against a key file.

Takes the derivation constants straight from the C++ sources, mirrors the engine's derivation in
Python and compares the results with the derived keys of a prod.keys file (header_key,
key_area_key_application_XX, titlekek_XX). Prints PASS/FAIL lines only, never key material.

    python -I check_key_derivation.py <prod.keys> [generation ...]
"""
import os
import re
import sys

try:
    from Crypto.Cipher import AES
except ImportError:
    sys.exit("needs pycryptodome (the same module nand_install.py uses)")

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))
ENGINE = os.path.join(ROOT, "libraries/libstratosphere/source/spl/impl/spl_ounce_key_engine.board.nintendo_ounce.cpp")
NCACFG = os.path.join(ROOT, "libraries/libstratosphere/source/fssrv/fssrv_nca_crypto_configuration.cpp")


def arrays_after(text, name):
    """All 16/32 byte brace initializers following `name` up to the next ';'."""
    i = text.index(name)
    j = text.index(";", i)
    out = []
    for m in re.finditer(r"\{([^{}]*)\}", text[i:j]):
        vals = re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))
        if len(vals) in (16, 32):
            out.append(bytes(int(v, 16) for v in vals))
    return out


def dec(key, data):
    return AES.new(key, AES.MODE_ECB).decrypt(data)


def load_keys(path):
    k = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if "=" not in line or line[0] in ";#":
                continue
            n, v = line.split("=", 1)
            try:
                k[n.strip().lower()] = bytes.fromhex(v.strip())
            except ValueError:
                pass
    return k


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    keys = load_keys(sys.argv[1])
    gens = [int(g, 16) for g in sys.argv[2:]] or [3, 5]
    eng = open(ENGINE, encoding="utf-8").read()
    cfg = open(NCACFG, encoding="utf-8").read()

    type_sources = arrays_after(eng, "KeyTypeSources[KeyType_Count][KeySize] =")
    seal_masks = arrays_after(eng, "SealKeyMasks[SealKey_Count][KeySize] =")
    titlekek_src = arrays_after(eng, "EsCommonTitleKeySource[KeySize] =")[0]
    keygen_src = arrays_after(eng, "KeyGenerationSource[KeySize] =")[0]
    ok = True

    def check(name, cond):
        nonlocal ok
        print("%s %s" % ("PASS" if cond else "FAIL", name))
        ok = ok and cond

    # The constants against the key file's own sources (public values; compared, not printed).
    check("aes_kek_generation_source == KeyTypeSources[0]", keys.get("aes_kek_generation_source") == type_sources[0])
    check("aes_key_generation_source == KeyGenerationSource", keys.get("aes_key_generation_source") == keygen_src)
    check("titlekek_source == EsCommonTitleKeySource", keys.get("titlekek_source") == titlekek_src)

    prod = cfg[cfg.index("DefaultNcaCryptoConfigurationProd"):]
    kaek_sources = arrays_after(prod, "Key Area Encryption Key Sources")
    hdr_source = arrays_after(prod, "Header Encryption Key Source")[0]
    hdr_enc = arrays_after(prod, "Encrypted Header Encryption Key")
    check("key_area_key_application_source == config", keys.get("key_area_key_application_source") == kaek_sources[0])
    check("header_kek_source == config", keys.get("header_kek_source") == hdr_source)

    def generate_kek(source, generation, option=0):
        master = keys["master_key_%02x" % max(generation - 1, 0)]
        key_type, seal = (option >> 1) & 0xF, (option >> 5) & 7
        static = bytes(a ^ b for a, b in zip(type_sources[key_type], seal_masks[seal]))
        return dec(dec(master, static), source)

    def generate_key(access_key, source):
        return dec(dec(access_key, keygen_src), source)

    # Header key: kek from the header kek source, then each encrypted half.
    hk = b"".join(generate_key(generate_kek(hdr_source, 0), half) for half in hdr_enc)
    check("derived NCA header key == header_key", hk == keys.get("header_key"))

    for gen in gens:
        # The engine maps the user generation g to master_key_(g - 1), and FS passes an NCA's
        # generation (already reduced by one) plus the engine's own -1: key file index N is user
        # generation N + 1. The key area key is what GenerateAesKey applies to the kek.
        kek = generate_kek(kaek_sources[0], gen + 1)
        name = "key_area_key_application_%02x" % gen
        if name in keys:
            check("derived " + name, dec(kek, keygen_src) == keys[name])
        else:
            print("SKIP " + name + " (not in key file)")
        if "master_key_%02x" % gen in keys and "titlekek_%02x" % gen in keys:
            # PrepareCommonEsTitleKey(source, generation g) decrypts with titlekek of master_key_(g - 1).
            check("derived titlekek_%02x" % gen, dec(keys["master_key_%02x" % gen], titlekek_src) == keys["titlekek_%02x" % gen])
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
