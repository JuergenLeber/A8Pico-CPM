"""
simfs.py — file services for the simulator

The engine calls the REAL service functions of firmware 1.6.56 (argument checks, state,
CRC comparison run as ARM code in Unicorn). Only the FatFS functions below them are
replaced by a dictionary {path: bytes}, optionally stored in a host folder.
"""
import os, struct
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import *

SERVICES = 0x1003A080
CTX, SESSION = 0x20034000, 0x20035000           # free RAM in the simulation
VARS = {0x2003C63C: SESSION, 0x2003C648: CTX, 0x2003C634: 1, 0x2003C638: 0, 0x2003C654: 0,
        0x2003C4BC: 0, 0x2003C4FC: 0, 0x2002BEB4: 0}
FLAGS = {0x2003F7C9: 1, 0x2003F7CC: 1, 0x2003F7CB: 0, 0x2003F7BE: 0, 0x2003F7C7: 0}
OK, DISK_ERR, NO_FILE, NO_PATH, EXIST = 0, 1, 4, 5, 8


def available(fw):
    return fw[SERVICES - 0x10000000:][:8] == struct.pack('<2I', 1, 0x78) and b'1.6.56' in fw


class SimFS:
    def __init__(self, uc, folder=None, fail_after=None):
        self.uc, self.folder, self.fail_after = uc, folder, fail_after
        self.files, self.dirs, self.open, self.log = {}, {'/'}, {}, []
        if folder:
            for root, _, names in os.walk(folder):
                d = '/' + os.path.relpath(root, folder).replace('.', '', 1).lstrip('/')
                self.dirs.add(d)
                for n in names:
                    self.files[d.rstrip('/') + '/' + n] = open(os.path.join(root, n), 'rb').read()
        for a, v in VARS.items():
            uc.mem_write(a, struct.pack('<I', v))
        for a, v in FLAGS.items():
            uc.mem_write(a, bytes([v]))
        uc.mem_write(CTX, b'\0' * 0x9C0)
        uc.mem_write(SESSION, b'\0' * 0x418)
        for addr, fn in {0x100220DC: self.f_mount, 0x10022140: self.f_open, 0x1002280C: self.f_close,
                         0x100228F4: self.f_lseek, 0x1002238C: self.f_read, 0x10022554: self.f_write,
                         0x10022EA0: self.f_mkdir, 0x10024144: self.replace_begin,
                         0x10024204: self.f_sync, 0x10024264: self.replace_end,
                         0x10022A90: self.f_opendir, 0x10022B48: self.f_readdir,
                         0x10022B14: self.f_close, 0x1001DBEC: self.nothing}.items():
            uc.hook_add(UC_HOOK_CODE, self.hook, fn, begin=addr, end=addr)

    def hook(self, uc, addr, size, fn):
        r = [uc.reg_read(x) for x in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
        uc.reg_write(UC_ARM_REG_R0, fn(*r))
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def string(self, a):
        return bytes(self.uc.mem_read(a, 256)).split(b'\0')[0].decode()

    def find(self, path):
        """stored spelling of a path (FAT ignores upper/lower case)"""
        for p in (*self.files, *self.dirs):
            if p.upper() == path.upper():
                return p
        head, _, name = path.rpartition('/')
        return self.find(head) + '/' + name if head else path

    def put32(self, a, v):
        self.uc.mem_write(a, struct.pack('<I', v))

    def nothing(self, *a): return OK
    f_mount = nothing

    def f_open(self, fil, path, mode, _):
        path = self.find(self.string(path))
        if path not in self.files:
            return NO_FILE if (path.rpartition('/')[0] or '/') in self.dirs else NO_PATH
        assert mode == 1, f"f_open mode {mode} not simulated"
        self.open[fil] = [path, self.files[path], 0]
        self.put32(fil + 0x0C, len(self.files[path]))
        return OK

    def f_close(self, fil, *_):
        self.open.pop(fil)
        return OK

    def f_lseek(self, fil, pos, *_):
        self.open[fil][2] = pos
        return OK

    def f_read(self, fil, buf, n, got):
        f = self.open[fil]
        d = bytes(f[1][f[2]:f[2] + n])
        self.uc.mem_write(buf, d)
        f[2] += len(d)
        self.put32(got, len(d))
        return OK

    def f_write(self, fil, buf, n, got):
        if self.fail_after is not None:
            self.fail_after -= 1
            if self.fail_after < 0:
                return DISK_ERR
        f = self.open[fil]
        assert f[2] == len(f[1])
        f[1] += self.uc.mem_read(buf, n)
        f[2] += n
        self.put32(got, n)
        return OK

    def f_sync(self, *_): return OK

    def f_opendir(self, d, path, *_):
        path = self.find(self.string(path))
        if path not in self.dirs:
            return NO_PATH
        inside = lambda p: p != '/' and (p.rpartition('/')[0] or '/') == path
        self.open[d] = [(p.rpartition('/')[2], len(self.files.get(p, b'')), p in self.dirs)
                        for p in sorted((*self.files, *self.dirs)) if inside(p)]
        return OK

    def f_readdir(self, d, info, *_):
        name, size, is_dir = self.open[d].pop(0) if self.open[d] else ('', 0, False)
        self.uc.mem_write(info, struct.pack('<IHHB', size, 0, 0, 0x10 if is_dir else 0x20))
        self.uc.mem_write(info + 0x16, name.encode() + b'\0')
        return OK

    def f_mkdir(self, path, *_):
        path = self.find(self.string(path))
        if path in self.dirs:
            return EXIST
        self.dirs.add(path)
        self.log.append('mkdir ' + path)
        if self.folder:
            os.makedirs(self.folder + path, exist_ok=True)
        return OK

    def replace_begin(self, state, fil, path, may_replace):
        path = self.find(self.string(path))
        if (path.rpartition('/')[0] or '/') not in self.dirs:
            return NO_PATH
        if path in self.files and not may_replace:
            return EXIST
        self.open[fil] = [path, bytearray(), 0]
        return OK

    def replace_end(self, state, fil, commit, _):
        path, data, _ = self.open.pop(fil)
        self.log.append(('save ' if commit else 'abort ') + path)
        if commit:
            self.files[path] = bytes(data)
            if self.folder:
                open(self.folder + path, 'wb').write(data)
        return OK
