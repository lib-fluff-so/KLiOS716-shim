#!/usr/bin/env python3
"""Checks the device tree built by src/dtbuild.c (the tree the shim hands XNU)."""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import adt  # noqa: E402


def u32(node, name):
    value = node.prop(name)
    assert value is not None and len(value) == 4, f'{node.name}/{name} is not u32'
    return struct.unpack('<I', value)[0]


def u64(node, name):
    value = node.prop(name)
    assert value is not None and len(value) == 8, f'{node.name}/{name} is not u64'
    return struct.unpack('<Q', value)[0]


def child(node, name):
    for c in node.children:
        if c.name == name:
            return c
    raise AssertionError(f'{node.name} has no child {name}')


def check(path):
    blob = path.read_bytes()
    root, end = adt.parse(blob)
    assert end == len(blob), f'tree ends at {end:#x}, file is {len(blob):#x}'
    assert root.name == 'device-tree'

    # Identity: the user space must believe it is on an iPhone X.
    assert root.prop('model') == b'iPhone10,3\0'
    assert root.prop('target-type') == b'D22\0'
    assert root.prop('target-sub-type') == b'D22AP\0'
    compat = root.prop('compatible').split(b'\0')
    assert b'D22AP' in compat and b'iPhone10,3' in compat and b'AppleARM' in compat
    assert u32(root, '#address-cells') == 2 and u32(root, '#size-cells') == 2

    chosen = child(root, 'chosen')
    assert u64(chosen, 'dram-base') == 0x140000000
    assert u64(chosen, 'dram-size') == 0xffeff000
    assert len(chosen.prop('random-seed')) == 64
    assert u32(chosen, 'chip-id') == 0x8015
    assert u32(chosen, 'board-id') == 0x06
    assert u32(chosen, 'display-scale') == 3
    assert chosen.prop('mac-address-wifi0') == bytes.fromhex('0008224b4c4d')
    assert len(chosen.prop('nvram-proxy-data')) == 0x2000
    assert u32(chosen, 'embedded-panic-log-size') == 0x100000

    mmap = child(chosen, 'memory-map')
    # v0129.adt's memory-map carries no RAMDisk: the root comes from the UFS
    # partition (kl7ufs=1 SYSTEM_PART=iosroot), not from a ramdisk image.
    assert mmap.prop('RAMDisk') is None

    defaults = child(root, 'defaults')
    assert u32(defaults, 'kern.vm_compressor') == 2

    product = child(root, 'product')
    assert product.prop('product-name') == b'iPhone X\0'
    assert child(product, 'haptics').prop('closed-loop') is not None

    # The platform expert panics without /options (IOPlatformExpert.cpp:1695).
    assert child(root, 'options') is not None

    pram = child(root, 'pram')
    assert struct.unpack('<2Q', pram.prop('reg')) == (0x23feff000, 0x100000)

    ufs = child(root, 'kl7-ufs')
    assert ufs.prop('compatible') == b'mediatek,mt8183-ufshci\0'
    # v0129.adt: two (addr, size) ranges with #address-cells/#size-cells = 2/2.
    assert struct.unpack('<8I', ufs.prop('reg')) == (0x11270000, 0, 0x2300, 0,
                                                     0x10001000, 0, 0x1000, 0)

    # The display engine's OVL reads a 32-bit address, so the buffer the GPU scales into
    # must live below 4 GiB; the shim hands XNU a free low region here (see main.c).
    scanout = child(root, 'kl7-scanout')
    assert scanout.prop('compatible') == b'tecnokl7,scanout\0'
    assert struct.unpack('<2Q', scanout.prop('reg')) == (0x42400000, 0x01000000)

    fbcon = child(root, 'kl7-fbcon')
    assert fbcon.prop('compatible') == b'tecno,kl7-framebuffer\0'
    assert struct.unpack('<2Q', fbcon.prop('reg')) == (0xFDFFF000, 0x1FF8000)
    assert u32(fbcon, 'width') == 1080
    assert u32(fbcon, 'height') == 2436
    assert u32(fbcon, 'stride') == 4352

    cpus = child(root, 'cpus')
    assert u32(cpus, '#address-cells') == 1 and u32(cpus, '#size-cells') == 0
    assert len(cpus.children) == 8, f'{len(cpus.children)} CPUs'
    for i, cpu in enumerate(cpus.children):
        small = i < 6
        assert cpu.name == f'cpu{i}'
        assert cpu.prop('compatible') == (b'arm,cortex-a55\0ARM,v8\0' if small
                                          else b'arm,cortex-a76\0ARM,v8\0')
        assert u32(cpu, 'reg') == i << 8
        assert u32(cpu, 'cpu-id') == i
        assert u32(cpu, 'cluster-id') == 0
        assert u32(cpu, 'cluster-type') == 0
        assert u32(cpu, 'die-cluster-id') == 0
        assert u32(cpu, 'cluster-core-id') == i
        assert u32(cpu, 'l2-cache-id') == i
        assert u32(cpu, 'l3-cache-id') == 0
        assert u32(cpu, 'timebase-frequency') == 13000000
        assert cpu.prop('state') == (b'running\0' if i == 0 else b'stopped\0')
        # No small-core: the A22 ADT has none, and with it GenericARMPE holds
        # the six A55s back for 28 s (only cpu0/cpu6/cpu7 run at first).
        assert cpu.prop('small-core') is None
        assert u32(cpu, 'clock-frequency') == (1800000000 if small else 2304000000)
        assert u32(cpu, 'bus-frequency') == 100000000
        assert u32(cpu, 'memory-frequency') == 1866000000
        assert u32(cpu, 'peripheral-frequency') == 13000000
        assert u32(cpu, 'fixed-frequency') == 13000000

    arm_io = child(root, 'arm-io')
    # The platform expert's provider: hw.target reads this "compatible"
    # (IODTPlatformExpert::getModelName); the A22 port's v0129.adt has it.
    assert arm_io.prop('compatible') == b'tecno,kl7-io\0arm-io\0'
    assert struct.unpack('<3Q', arm_io.prop('ranges')) == (0, 0x0c000000, 0x14000000)
    gic = child(arm_io, 'gic')
    assert gic.prop('compatible') == b'arm,gic-v3\0'
    assert struct.unpack('<4Q', gic.prop('reg')) == (0, 0x10000, 0x40000, 0x100000)
    # No uart0, exactly like the A22 port's v0129.adt: a PL011 driver bound to
    # the clock-gated MTK UART never reports transmit-ready and hangs the first
    # kprintf character after the framebuffer console has been cleared.
    assert not any(c.name == 'uart0' for c in arm_io.children)

    print(f'RESULT: device tree validated ({len(blob)} bytes, 8 CPUs, GIC 0x0c000000/0x0c040000)')


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f'usage: {Path(sys.argv[0]).name} BUILT.adt')
    check(Path(sys.argv[1]))


if __name__ == '__main__':
    main()
