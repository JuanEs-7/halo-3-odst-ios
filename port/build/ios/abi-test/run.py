#!/usr/bin/env python3
"""Runs the ABI test on an emulated ARM64 processor (pip install unicorn), so it needs no Apple hardware.

  run.py LLVM_BIN MS_RETARGET WORK_DIR
"""
import os
import struct
import subprocess
import sys

import unicorn
from unicorn import arm64_const as reg

HERE = os.path.dirname(os.path.abspath(__file__))
TRIPLE = 'arm64-apple-ios16.0'
STACK, RETURN = 0x70000000, 0x60000000


def build(llvm, retarget, work):
    def run(tool, *arguments):
        subprocess.run([os.path.join(llvm, tool) if tool != retarget else tool, *arguments], check=True, cwd=work)
    run('clang++', '--target=aarch64-pc-windows-msvc-elf', '-ffixed-x18', '-O2', '-emit-llvm', '-c',
        os.path.join(HERE, 'game.cpp'), '-o', 'game.bc')
    run(retarget, 'game.bc', 'game.ios.bc', '--triple', TRIPLE)
    run('clang', '--target=' + TRIPLE, '-mcpu=apple-a12', '-O2', '-emit-llvm', '-c', os.path.join(HERE, 'host.c'),
        '-o', 'host.bc')
    run(retarget, '--host', 'host.bc', 'host.ios.bc')
    for name in ('game', 'host'):
        run('llc', '-O2', '-mcpu=apple-a12', '-relocation-model=pic', '-filetype=obj', name + '.ios.bc', '-o', name + '.o')
    run('ld64.lld', '-arch', 'arm64', '-platform_version', 'ios', '16.0', '16.0', '-dylib', 'game.o', 'host.o', '-o', 'test')
    return os.path.join(work, 'test')


def load(machine, path):
    """Maps the image's segments and returns its symbols."""
    with open(path, 'rb') as file:
        data = file.read()
    symbols, at = {}, 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        command, size = struct.unpack_from('<II', data, at)
        if command == 0x19:  # LC_SEGMENT_64
            address, memory, offset, length = struct.unpack_from('<QQQQ', data, at + 24)
            if memory and length:
                machine.mem_map(address, (memory + 0xfff) & ~0xfff)
                machine.mem_write(address, data[offset:offset + length])
        elif command == 2:  # LC_SYMTAB
            table, count, strings, _ = struct.unpack_from('<IIII', data, at + 8)
            for i in range(count):
                name, _, _, _, value = struct.unpack_from('<IBBHQ', data, table + 16 * i)
                symbols[data[strings + name:data.index(b'\0', strings + name)].decode()] = value
        at += size
    return symbols


def main():
    machine = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
    os.makedirs(sys.argv[3], exist_ok=True)
    symbols = load(machine, build(sys.argv[1], os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3])))
    machine.mem_map(STACK, 0x100000)
    machine.mem_map(RETURN, 0x1000)
    machine.reg_write(reg.UC_ARM64_REG_CPACR_EL1, 3 << 20)  # floating point on
    variadic = 0
    for value in (1, 2.5, 3, 4, 5.5, 6, 7, 8.5, 9):
        variadic = variadic * 2 + value
    expected = {
        'narrow arguments': 0 * 10000 + 7 * 100 + 5 * 10 - 1,
        'more arguments than registers': 36 + 9 * 10 - 10 + 1100 + 3 + 9 + 100000,
        'structures by value': 1 + 20 + 300 + 4500 + 280000 + 6000000 + 60000000,
        'structures returned': 5 + 110 + 600 + 13 + 17 + 4 + 4000,
        'variadic': int(variadic * 2),
        'floating point': sum(i * i for i in range(1, 11)),
        'narrow results of host code': 100 - 2,
        'callback into the game': 1 - 6 + 21 + 21 - 40 + 70 + 12,
        'narrow results of game code': 1 - 20 + 254 * 100000,
    }
    failures = 0
    for i, (name, want) in enumerate(expected.items()):
        for register in range(8, 18):
            machine.reg_write(getattr(reg, 'UC_ARM64_REG_X%d' % register), 0xdeadbeefdeadbeef)
        machine.reg_write(reg.UC_ARM64_REG_SP, STACK + 0xf0000)
        machine.reg_write(reg.UC_ARM64_REG_LR, RETURN)
        machine.reg_write(reg.UC_ARM64_REG_X0, i)
        machine.emu_start(symbols['_game_test'], RETURN)
        got = struct.unpack('<i', struct.pack('<I', machine.reg_read(reg.UC_ARM64_REG_X0) & 0xffffffff))[0]
        failures += got != want
        print('%-4s %s%s' % ('ok' if got == want else 'FAIL', name, '' if got == want else ': %d, not %d' % (got, want)))
    return failures != 0


if __name__ == '__main__':
    sys.exit(main())
