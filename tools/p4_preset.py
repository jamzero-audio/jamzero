#!/usr/bin/env python3
"""Predicts what a whole preset costs on the ESP32-P4 board, at rest and while the screen draws, and what it fetches from the PSRAM.

It runs the pedal's own firmware in the emulator, a guitar on its I2S, follows five audio blocks instruction by instruction, then adds the waits of
the core (p4_cost.py) and passes every address through a model of the caches, which the other core empties while it draws.

  make esp32                                   builds the firmware
  ESP_EMU=... tools/p4_preset.py ac30-tb ...   presets of the package, by id (needs esp-emu 1.0 or later: the I2S)
"""
import argparse, collections, concurrent.futures, math, os, re, shutil, socket, struct, subprocess, sys, tempfile, time

from p4_cost import BLOCK, ROOT, Gdb, cycles, disassemble, tool

BUILD = os.path.join(ROOT, 'platforms/esp32p4/build-pedal')
ELF = os.path.join(BUILD, 'jamzero_p4.elf')
FOLLOWED = 5     # blocks
PERIOD = 533333  # cycles between two blocks

L2_HIT = 9       # measured: a 64-byte line the first cache lost
MISS = 161       # measured: one that is only in PSRAM, the other core idle
# While the screen draws the other core fills the L2 cache and shares the PSRAM. ASSUMED: both values were chosen on three presets
# (measured: 150 cycles for each 64-byte line, all of them lost, beside a program that only reads the PSRAM)
DRAW_MISS = 230
DRAW_EVERY = 300  # cycles between two lines of its own


class Cache:
    """Set associative, the oldest line leaves (ASSUMED)."""

    def __init__(self, kib, ways, line):
        self.shift, self.ways = line.bit_length() - 1, ways
        self.sets = [collections.OrderedDict() for _ in range(kib * 1024 // ways // line)]

    def hit(self, address):
        line = address >> self.shift
        lines = self.sets[line % len(self.sets)]
        if line in lines:
            lines.move_to_end(line)
            return True
        lines[line] = True
        if len(lines) > self.ways: lines.popitem(False)
        return False


def external(address): return 0x40000000 <= address < 0x4c000000


def replay(blocks, code, drawing):
    """% of a block for each one once the caches are warm, and the lines fetched from the PSRAM by the instruction that asked."""
    codeCache, dataCache, shared = Cache(16, 4, 64), Cache(64, 2, 64), Cache(256, 8, 128)
    costs, fetched, other = [], collections.Counter(), 0
    miss = DRAW_MISS if drawing else MISS
    for turn in range(3):
        for rows in blocks:
            each, now, following, line = cycles(rows, code) / len(rows), 0.0, 0.0, -1

            def draw(until):
                nonlocal following, other
                while drawing and following < until:
                    other = (other + 1) % 16384
                    address = 0x4a000000 + other * 128
                    shared.hit(address), dataCache.hit(address), dataCache.hit(address + 64)
                    following += DRAW_EVERY

            for row in rows:
                now += each
                draw(now)
                pc = row[32]
                if pc >> 6 != line:
                    line = pc >> 6
                    if not codeCache.hit(pc):
                        now += L2_HIT
                        if external(pc) and not shared.hit(pc):
                            now += miss
                            if turn: fetched['code', pc] += 1
                memory = code.get(pc, (0,) * 5)[4]
                if memory:
                    address = (row[memory[1]] + memory[0]) & 0xffffffff
                    if not dataCache.hit(address):
                        now += L2_HIT
                        if external(address) and not shared.hit(address):
                            now += miss
                            if turn: fetched['data', pc] += 1
            draw(PERIOD)
            if turn: costs.append(now / BLOCK)
    return costs, fetched, 2 * len(blocks)


def guitar(path):
    """Eight seconds of plucked notes, 32-bit stereo at 48 kHz."""
    data = bytearray()
    for i in range(48000 * 8):
        t = (i % 24000) / 48000
        w = 2 * math.pi * (110, 146.8, 196, 246.9)[i // 24000 % 4] * t
        data += struct.pack('<i', int(2147483647 * 0.25 * math.exp(-4 * t) * (math.sin(w) + 0.5 * math.sin(2 * w)) / 1.5)) * 2
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' + struct.pack('<IHHIIHH', 16, 1, 2, 48000, 384000, 8, 32) + b'data' + struct.pack('<I', len(data)) + data)


def follow(preset, emulator, folder, read, write):
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    log = os.path.join(folder, preset + '.log')
    with open(log, 'w') as out:
        process = subprocess.Popen([emulator, '--chip', 'esp32p4', '--firmware', os.path.join(folder, 'pedal.bin'), '--i2c-dev', '0:0x10', '--net', 'user', '--psram-size', '32M',
                                    '--i2s-wav-in', os.path.join(folder, 'guitar.wav'), '--gdb', str(port), '--timeout', '240'], stdin=subprocess.PIPE, stdout=out, stderr=out)
        try:
            gdb = Gdb(port)
            gdb.ask('Z1,%x,4' % read)
            gdb.ask('c')
            back = gdb.registers()[1]  # the first instruction after a block was read
            gdb.ask('z1,%x,4' % read)
            gdb.ask('Z1,%x,4' % back)
            for _ in range(100): gdb.ask('c')
            process.stdin.write(('{"jsonrpc":"2.0","id":7,"method":"preset.select","params":{"id":"%s"}}\n' % preset).encode())
            process.stdin.flush()
            for i in range(6000):
                gdb.ask('c')
                answer = re.search(r'^\{.*"id":7\b.*$', open(log, errors='replace').read(), re.M) if i % 100 == 0 else None
                if answer: break
            if not answer or '"ok"' not in answer[0]: raise RuntimeError('%s: %s' % (preset, answer[0] if answer else 'no answer'))
            for _ in range(400): gdb.ask('c')
            blocks = []
            for _ in range(FOLLOWED):
                gdb.ask('c')
                blocks.append(gdb.follow(write))
            # Goes on alone: the firmware says its own mean every 5 s, the first whole window is the second line from here
            text = lambda: re.findall(r'processing per block: mean ([\d.]+)%', open(log, errors='replace').read())
            before = len(text())
            gdb.ask('z1,%x,4' % back)
            gdb.link.close()
            while len(text()) < before + 2 and process.poll() is None: time.sleep(0.2)
            if len(text()) < before + 2: raise RuntimeError(preset + ': the emulator stopped before the firmware gave its mean')
            return blocks, float(text()[before + 1])
        finally:
            process.kill()


def study(preset, emulator, folder, read, write, code):
    blocks, mean = follow(preset, emulator, folder, read, write)
    # A block may cost more than the next one: the ratios come from those followed, the number of instructions from the mean of thousands
    scale = mean / (sum(map(len, blocks)) / len(blocks) / BLOCK)
    result = [replay(blocks, code, drawing) for drawing in (False, True)]
    return preset, mean, *[([scale * c for c in costs], fetched, count) for costs, fetched, count in result]


def main():
    options = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    options.add_argument('presets', nargs='+')
    options.add_argument('--fetches', type=int, default=12, help='functions listed by lines fetched while the screen draws')
    options = options.parse_args()
    emulator = os.environ.get('ESP_EMU') or shutil.which('esp-emu') or sys.exit('esp-emu not found')
    if not os.path.exists(ELF): sys.exit('build the firmware first: make esp32')
    symbols = sorted((int(m[1], 16), m[2]) for m in re.finditer(r'^([0-9a-f]+) [tTwW] (.+)$', subprocess.run([tool('nm'), '-C', ELF], capture_output=True, text=True, check=True).stdout, re.M))
    address = lambda name: next(a for a, n in symbols if n.startswith('jamzero::esp::EspI2sPort::%s(' % name))
    code = disassemble(ELF)

    def function(pc):
        import bisect
        return symbols[max(0, bisect.bisect_right(symbols, (pc, chr(0x10ffff))) - 1)][1]

    with tempfile.TemporaryDirectory() as folder:
        # The flash image from the parts the build lists
        image = bytearray(b'\xff' * 0x1000000)
        for at, name in re.findall(r'^(0x[0-9a-f]+) (\S+)$', open(os.path.join(BUILD, 'flash_args')).read(), re.M):
            part = open(os.path.join(BUILD, name), 'rb').read()
            image[int(at, 16):int(at, 16) + len(part)] = part
        open(os.path.join(folder, 'pedal.bin'), 'wb').write(image)
        guitar(os.path.join(folder, 'guitar.wav'))
        with concurrent.futures.ProcessPoolExecutor(min(3, len(options.presets))) as pool:
            jobs = [pool.submit(study, p, emulator, folder, address('read'), address('write'), code) for p in options.presets]
            for job in jobs:
                preset, counted, (rest, _, _), (drawn, fetched, count) = job.result()
                mean = lambda x: sum(x) / len(x)
                print('%-18s emulator %.1f%%  at rest %.1f%%  while the screen draws %.1f%% (worst followed %.1f%%), %d lines fetched a block' %
                      (preset, counted, mean(rest), mean(drawn), max(drawn), sum(fetched.values()) / count))
                by = collections.Counter()
                for (kind, pc), n in fetched.items(): by[kind, function(pc)] += n
                for (kind, name), n in by.most_common(options.fetches): print('    %4d %s  %s' % (round(n / count), kind, name[:130]))


if __name__ == '__main__':
    main()
