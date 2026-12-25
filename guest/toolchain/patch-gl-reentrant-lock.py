#!/usr/bin/env python3
"""patch-gl-reentrant-lock.py IN OUT : drop GL calls that re-enter the guest GL client's connection lock.

Why: ioquake3's SIGTERM handler calls glDeleteTextures while the same thread waits inside DGReadDrawable for a reply.
The nested call relocks connection->lock and deadlocks: the screen freezes until kill -9. Apple's software GL survives
this (tests/guest-gl/sigreent.c). Making the lock recursive is WORSE: the nested request goes onto the busy connection
and the guest kernel panicked (pmap_flush_tlbs timeout). The library cannot be rebuilt here (its generator needs a
10.9 SDK), so, in each slice:
  * the first pthread_mutex_init in DGCreateContext (connection->lock) gets an ERRORCHECK attribute, so a relock by
    the owner returns EDEADLK instead of blocking;
  * every call of pthread_mutex_lock goes through a stub that, on EDEADLK, sets connection->dead. DGSubmit tests
    that right after locking and then sends nothing. No other mutex here can return EDEADLK.
The interrupted request is never resumed by such a handler (the process exits); if it were, that process's GL would
stay dead, not hang. Code and data go into unused padding before __text; nothing moves; no new imports.

Refuses any input whose SHA-256 is not listed (the addresses belong to that exact file)."""
import hashlib, struct, sys

# sha256 -> {cputype: (the connection->lock init call, the pthread_mutex_lock symbol stub)}
KNOWN = {
    "a091d094f9c56fa7": {0x01000007: (0x65783, 0x7d3cc), 7: (0x6c17e, 0x8609a)},   # Snow Leopard
    "6c9a8ca35041dd83": {0x01000007: (0x55b43, 0x6b50a), 7: (0x5a57e, 0x72318)},   # Lion
}
# pthread_mutexattr_t of type PTHREAD_MUTEX_ERRORCHECK as 10.6's libpthread builds it (mutexattr-dump.c)
ATTR = {0x01000007: bytes.fromhex("4158544d000000000000000064000000"), 7: bytes.fromhex("4158544d0000000064000000")}
LOCK_CALLS = 30   # call sites per slice (from the disassembly); a different count means a false match
# offsetof(struct DGConnection, lock): connection->dead is the int at offset 4
LOCK_OFFSET = {0x01000007: 0xa168, 7: 0x9b2c}
EDEADLK = 11
ROOM = 0x100   # stubs + attribute, placed this far before __text


def rel(to, after):
    return struct.pack("<i", to - after)


def layout(s):
    """(address of __text, end of the load commands) of a thin Mach-O slice whose __TEXT starts at address 0."""
    is64 = struct.unpack("<I", s[:4])[0] == 0xfeedfacf
    n, cmds = struct.unpack("<2I", s[16:24])
    p = start = 32 if is64 else 28
    for _ in range(n):
        cmd, size = struct.unpack("<2I", s[p:p + 8])
        if cmd in (1, 0x19) and s[p + 8:p + 24].rstrip(b"\0") == b"__TEXT":
            if is64:
                vmaddr, fileoff = struct.unpack("<Q", s[p + 24:p + 32])[0], struct.unpack("<Q", s[p + 40:p + 48])[0]
            else:
                vmaddr, fileoff = struct.unpack("<I", s[p + 24:p + 28])[0], struct.unpack("<I", s[p + 32:p + 36])[0]
            assert vmaddr == 0 and fileoff == 0, "__TEXT does not start at 0"
            q = p + (72 if is64 else 56)
            assert s[q:q + 16].rstrip(b"\0") == b"__text"
            text = struct.unpack("<Q", s[q + 32:q + 40])[0] if is64 else struct.unpack("<I", s[q + 32:q + 36])[0]
            return text, start + cmds
        p += size
    raise SystemExit("no __TEXT segment")


def target(s, site):
    return site + 5 + struct.unpack("<i", s[site + 1:site + 5])[0]


def patch_slice(s, cpu, init_site, lock_stub):
    text, cmds_end = layout(s)
    base = (text - ROOM) & ~15
    assert base >= cmds_end + 0x40 and not any(s[base:text]), "no free padding before __text"
    sites = [i for i in range(text, len(s) - 5) if s[i] == 0xe8 and target(s, i) == lock_stub and i < lock_stub]
    assert len(sites) == LOCK_CALLS, "expected %d lock calls, found %d" % (LOCK_CALLS, len(sites))
    assert s[init_site] == 0xe8
    init = target(s, init_site)
    attr, init_hook, lock_hook = base, base + 0x20, base + 0x40
    dead = 4 - LOCK_OFFSET[cpu]
    s[attr:attr + len(ATTR[cpu])] = ATTR[cpu]
    if cpu == 0x01000007:
        a = b"\x48\x8d\x35" + rel(attr, init_hook + 7)               # lea rsi,[rip+attr]
        a += b"\xe9" + rel(init, init_hook + 12)                       # jmp pthread_mutex_init
        b = b"\x57\xe8" + rel(lock_stub, lock_hook + 6) + b"\x5f"      # push rdi; call lock; pop rdi
        b += b"\x83\xf8" + bytes([EDEADLK]) + b"\x75\x0a"              # cmp eax,EDEADLK; jne ret
        b += b"\xc7\x87" + struct.pack("<iI", dead, 1) + b"\xc3"        # mov dword [rdi+dead],1; ret
    else:
        a = b"\xe8\0\0\0\0\x58\x05" + rel(attr, init_hook + 5)          # eax = &attr
        a += b"\x89\x44\x24\x08" + b"\xe9" + rel(init, init_hook + 20)     # [esp+8] = eax; jmp pthread_mutex_init
        b = b"\x83\xec\x08\xff\x74\x24\x0c"                                 # sub esp,8; push [esp+12] (16-byte aligned call)
        b += b"\xe8" + rel(lock_stub, lock_hook + 12) + b"\x83\xc4\x0c"       # call lock; add esp,12
        b += b"\x83\xf8" + bytes([EDEADLK]) + b"\x75\x0e"                    # cmp eax,EDEADLK; jne ret
        b += b"\x8b\x4c\x24\x04\xc7\x81" + struct.pack("<iI", dead, 1)        # ecx = mutex; mov dword [ecx+dead],1
        b += b"\xc3"
    s[init_hook:init_hook + len(a)] = a
    s[lock_hook:lock_hook + len(b)] = b
    s[init_site + 1:init_site + 5] = rel(init_hook, init_site + 5)
    for site in sites:
        s[site + 1:site + 5] = rel(lock_hook, site + 5)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    data = bytearray(open(src, "rb").read())
    key = hashlib.sha256(data).hexdigest()[:16]
    if key not in KNOWN:
        raise SystemExit("%s: unknown file (sha256 %s...): not patched" % (src, key))
    assert struct.unpack(">I", data[:4])[0] == 0xcafebabe, "not a fat file"
    for i in range(struct.unpack(">I", data[4:8])[0]):
        cpu, _, off, size, _ = struct.unpack(">5I", data[8 + 20 * i:28 + 20 * i])
        s = bytearray(data[off:off + size])
        patch_slice(s, cpu, *KNOWN[key][cpu])
        data[off:off + size] = s
    open(dst, "wb").write(data)
    print("%s -> %s (reentrant calls dropped, sha256 %s...)" % (src, dst, hashlib.sha256(data).hexdigest()[:16]))


main()
