#!/usr/bin/env python3
"""Dump what a libfdpio build (any version, incl. libfdpio2) returns for a URL set, as JSON, for A/B diffs.

usage: fdpio_dump.py LIBFDPIO_SO URLS_TXT > out.json
"""
import ctypes
import hashlib
import json
import os
import sys

lib = ctypes.CDLL(sys.argv[1])
lib.fdpio_open.argtypes = [ctypes.c_char_p, ctypes.c_int]
lib.fdpio_read.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t]
lib.fdpio_read.restype = ctypes.c_ssize_t
lib.fdpio_lseek.argtypes = [ctypes.c_int, ctypes.c_long, ctypes.c_int]
lib.fdpio_lseek.restype = ctypes.c_long
lib.fdpio_error_string.restype = ctypes.c_char_p


class Stat(ctypes.Structure):   # only st_size/st_mode/st_mtime are read, via os.stat_result layout
    _fields_ = [("raw", ctypes.c_char * 256)]


CB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_void_p)


def read_all(fd, chunk=1 << 20):
    h, buf = hashlib.sha256(), ctypes.create_string_buffer(chunk)
    n_total = 0
    while True:
        n = lib.fdpio_read(fd, buf, chunk)
        if n < 0:
            raise OSError(lib.fdpio_error_string().decode())
        if n == 0:
            return h.hexdigest(), n_total
        h.update(buf.raw[:n])
        n_total += n


def read_at(fd, off, n):
    buf = ctypes.create_string_buffer(n)
    lib.fdpio_lseek(fd, off, os.SEEK_SET)
    got = lib.fdpio_read(fd, buf, n)
    return hashlib.sha256(buf.raw[:max(got, 0)]).hexdigest(), got


def stat(url):
    # struct stat layout is platform-specific; use the libc helpers via a
    # tiny C shim would be overkill: report is_dir/size through listdir and
    # read_all instead, and only the return code here.
    st = Stat()
    rc = lib.fdpio_stat(url.encode(), ctypes.byref(st))
    return rc


out = {}
for line in open(sys.argv[2]):
    line = line.strip()
    if not line or line.startswith("#"):
        continue
    kind, url = line.split(None, 1)
    if kind == "file":
        fd = lib.fdpio_open(url.encode(), os.O_RDONLY)
        if fd < 0:
            out[url] = {"error": lib.fdpio_error_string().decode()}
            continue
        whole, size = read_all(fd)
        offs = [0, size // 3, max(size - 100, 0)]
        out[url] = {"sha256": whole, "size": size,
                    "reads": [read_at(fd, o, 4096) for o in offs],
                    "stat_rc": stat(url)}
        lib.fdpio_close(fd)
    else:
        entries = []
        cb = CB(lambda name, is_dir, _: entries.append([name.decode(), is_dir]) or 0)
        rc = lib.fdpio_listdir(url.encode(), cb, None)
        out[url] = {"rc": rc, "entries": sorted(entries), "stat_rc": stat(url)}
json.dump(out, sys.stdout, indent=1, sort_keys=True)
