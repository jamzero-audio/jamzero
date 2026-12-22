#!/usr/bin/env python3
"""Predicts what an effect costs on the ESP32-P4 board, without the board.

The emulator counts one cycle per instruction. This follows two blocks of each effect in it, instruction by instruction (its GDB port), and adds
the waits measured on the board by platforms/esp32p4/probes/core: results that are not ready, divisions, jumps, lines read from the PSRAM.

  (cd platforms/esp32p4/probes/stages && ./run.sh)     builds the probe (ESP-IDF loaded)
  tools/p4_cost.py [effect ...]                        every effect, or those named (reverb, phaser_90...)
  tools/p4_cost.py --board log.txt                     beside the figures of './run.sh flash > log.txt'
ESP_EMU names another emulator than the esp-emu of the PATH.
"""
import argparse, concurrent.futures, glob, os, re, shutil, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROBE = os.path.join(ROOT, 'platforms/esp32p4/probes/stages')
BLOCK = 400e6 * 64 / 48000 / 100  # cycles in 1% of a block

# Measured on the board (rev v3.2), in cycles from an instruction to one that uses its result
FAST = {'fadd.s', 'fsub.s', 'fmul.s'}
LONG = {'fmadd.s', 'fmsub.s', 'fnmsub.s', 'fnmadd.s'}
DIVIDE = {'fdiv.s', 'fsqrt.s'}
LOADS = {'flw', 'lw', 'lbu', 'lhu', 'lb', 'lh', 'mul'}
DIVISION = 17     # one at a time
PSRAM_LINE = 160  # a 128-byte line that is in no cache
JUMP = 1          # ASSUMED: 2 measured alone, 0 in some loops; 1 fits the effects best (the only value chosen that way)
L2_BYTES = 200000  # ASSUMED: an effect with less PSRAM than this stays in the L2 cache from one block to the next

BRANCHES = {'beqz', 'bnez', 'beq', 'bne', 'blt', 'bge', 'bltu', 'bgeu', 'blez', 'bgez', 'bgtz', 'bltz', 'bgt', 'ble', 'bgtu', 'bleu'}
JUMPS = {'j', 'jal', 'jalr', 'jr', 'ret'}
REGISTERS = 'zero ra sp gp tp t0 t1 t2 s0 s1 a0 a1 a2 a3 a4 a5 a6 a7 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 t3 t4 t5 t6'.split()


def latency(op):
    if op in LONG: return 4
    if op in DIVIDE: return DIVISION
    if op in LOADS: return 2
    return 3 if op in FAST or (op[0] == 'f' and op != 'fsw') else 1


class Gdb:
    """The few requests of the GDB protocol needed here."""

    def __init__(self, port):
        for _ in range(200):
            try:
                self.link = socket.create_connection(('127.0.0.1', port), 2)
                break
            except OSError:
                time.sleep(0.05)
        else:
            raise RuntimeError('the emulator did not open its GDB port')
        self.link.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.link.settimeout(60)
        self.data = b''
        self.ask('qSupported:swbreak+')
        self.link.sendall(b'+')
        self.ask('QStartNoAckMode')
        self.link.sendall(b'+')

    def read(self):
        while True:
            start = self.data.find(b'$')
            end = self.data.find(b'#', start) if start >= 0 else -1
            if end >= 0 and len(self.data) >= end + 3:
                reply, self.data = self.data[start + 1:end], self.data[end + 3:]
                return reply.decode()
            more = self.link.recv(65536)
            if not more: raise RuntimeError('the emulator closed its GDB port')
            self.data += more

    def ask(self, text):
        self.link.sendall(b'$%s#%02x' % (text.encode(), sum(text.encode()) & 255))
        return self.read()

    def registers(self, reply=None):
        reply = reply or self.ask('g')
        return [int.from_bytes(bytes.fromhex(reply[8 * i:8 * i + 8]), 'little') for i in range(33)]

    def follow(self, end=None):
        """The registers before each instruction of this task, up to the return of the function it is stopped in, or up to an address."""
        rows = [self.registers()]
        back, stack = rows[0][1], rows[0][2]
        while len(rows) < 1000000:
            self.link.sendall(b'$s#73$g#67' * 128)  # in one go: 40 times faster than one by one
            found = None
            for _ in range(128):
                self.read()
                now = self.registers(self.read())
                if found is None and (now[32] == end if end else now[32] == back and now[2] == stack): found = now
                if found is None and stack - 12288 < now[2] <= stack + 2048: rows.append(now)  # an interrupt has a stack of its own
            if found: return rows
        raise RuntimeError('the block does not end')


def tool(name):
    path = shutil.which('riscv32-esp-elf-' + name) or next(iter(sorted(glob.glob(os.path.expanduser('~/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-' + name)), reverse=True)), None)
    return path or sys.exit('riscv32-esp-elf-%s not found: load ESP-IDF first' % name)


def disassemble(elf=os.path.join(PROBE, 'build/stages_probe.elf')):
    code = {}
    elfs = [elf] + sorted(glob.glob(os.path.expanduser('~/.espressif/tools/esp-rom-elfs/*/esp32p4*rom.elf')))[-1:]
    for elf in reversed(elfs):
        for line in subprocess.run([tool('objdump'), '-d', '--no-show-raw-insn', elf], capture_output=True, text=True, check=True).stdout.splitlines():
            m = re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)', line)
            if m: code[int(m[1], 16)] = decode(m[2], m[3].split('<')[0].split('#')[0])
    return code


def decodeVector(op, text):
    """The PIE instructions of the NAM kernels: one cycle each, their results after 1 to 3."""
    name, names = op[4:], [x.strip() for x in text.split(',')]
    vectors = [x for x in names if re.fullmatch(r'q\d', x)]
    others = [x for x in names if re.fullmatch(r'[ast]\d+', x)]
    loads, stores = name.startswith(('vld', 'ld')), name.startswith(('vst', 'st'))
    memory = (0, REGISTERS.index(others[0])) if (loads or stores) and others else None
    if stores or name.startswith(('vmulas', 'zero.qacc', 'zero.xacc')): return op, None, others if stores else vectors, 1, memory
    if name.startswith('movx.w'): return op, 'sar', others, 1, memory
    if name.startswith('movx.r'): return op, others[0] if others else None, [], 1, memory
    waits = others if loads or name.startswith('srcmb') else vectors[1:] + (['sar'] if name.startswith('vmul') else [])
    return op, vectors[0] if vectors else None, waits, 3 if name.startswith('vmul') else 2 if loads or name.startswith('srcmb') else 1, memory


def decode(op, text):
    if op.startswith('esp.'): return decodeVector(op, text)
    names = [r for r in re.findall(r'[a-z]+\d*', text) if re.fullmatch(r'ra|sp|gp|tp|f?[ast]\d+|ft\d+', r)]
    memory = re.search(r'(-?\d+)\((\w+)\)', text)
    memory = (int(memory[1]), REGISTERS.index(memory[2])) if memory and op not in JUMPS else None
    writes = names and op not in BRANCHES and op not in JUMPS and op not in ('sw', 'sb', 'sh', 'fsw')
    waits = names[1:] if writes or op == 'fsw' else names  # a float to store is not waited for
    return op, names[0] if writes else None, waits, latency(op), memory


def cycles(rows, code):
    """Cycles of a block on the board's core, every line in the first cache."""
    ready, now, divider = {}, 0, 0
    for i, row in enumerate(rows):
        op, target, waits, wait, _ = code.get(row[32], ('?', None, (), 1, None))
        now = max([now + 1] + [ready.get(r, 0) for r in waits])
        if target and target[0] == 'f': now = max(now, ready.get(target, -9) + 1)  # nor may two results reach a register out of order
        if op in DIVIDE:
            now = max(now, divider)
            divider = now + DIVISION - 1
        if target: ready[target] = now + wait
        after = rows[i + 1][32] if i + 1 < len(rows) else row[32] + 4
        if op in JUMPS or (op in BRANCHES and after - row[32] not in (2, 4)): now += JUMP
    return now


def psramLines(rows, code):
    lines = set()
    for row in rows:
        memory = code.get(row[32], (0,) * 5)[4]
        if memory:
            address = (row[memory[1]] + memory[0]) & 0xffffffff
            if 0x48000000 <= address < 0x4c000000: lines.add(address >> 7)
    return lines


def measure(number, code, entry, emulator, folder):
    image = bytearray(open(os.path.join(PROBE, 'build/merged-binary.bin'), 'rb').read())
    image[0x9000:0x9008] = (0x31474154).to_bytes(4, 'little') + number.to_bytes(4, 'little')
    path = os.path.join(folder, '%d.bin' % number)
    with open(path, 'wb') as f: f.write(image)
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    with open(path + '.log', 'w+') as log:
        process = subprocess.Popen([emulator, '--chip', 'esp32p4', '--firmware', path, '--gdb', str(port), '--timeout', '120', '--exit-on', 'PROBE_DONE'], stdout=log, stderr=log)
        try:
            gdb = Gdb(port)
            gdb.ask('Z1,%x,4' % entry)
            blocks = []
            for _ in range(2):
                gdb.ask('c')
                blocks.append(gdb.follow())
            gdb.link.close()  # it goes on alone and prints the mean of its 400 blocks
            process.wait(60)
        finally:
            process.kill()
        log.seek(0)
        m = re.search(r'STAGE (\S+)\s+rest\s+([\d.]+).*psram (\d+)', log.read())
    if not m: raise RuntimeError('effect %d printed nothing' % number)
    # Cycles per instruction from the two blocks followed, the number of instructions from the mean
    each = sum(cycles(b, code) for b in blocks) / sum(map(len, blocks))
    lines = len(psramLines(blocks[1], code) - psramLines(blocks[0], code)) if int(m[3]) > L2_BYTES else 0
    return m[1], float(m[2]), float(m[2]) * each + lines * PSRAM_LINE / BLOCK, lines


def main():
    options = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    options.add_argument('effects', nargs='*')
    options.add_argument('--board', help='output of the same probe on the board')
    options = options.parse_args()
    emulator = os.environ.get('ESP_EMU') or shutil.which('esp-emu') or sys.exit('esp-emu not found')
    if not os.path.exists(os.path.join(PROBE, 'build/merged-binary.bin')): sys.exit('build the probe first: platforms/esp32p4/probes/stages/run.sh')
    board = {}
    if options.board:
        board = {m[1]: float(m[2]) for m in re.finditer(r'STAGE (\S+)\s+rest\s+([\d.]+)', open(options.board).read())}
    enum = re.search(r'enum class StageType[^{]*\{([^}]*)\}', open(os.path.join(ROOT, 'libs/dsp/include/jamzero/dsp/stage_effect.hpp')).read())[1]
    numbers = [i for i, name in enumerate(n.strip() for n in enum.split(',')) if name not in ('None', 'Count', 'FuzzMaker')]  # the probe has no Fuzz Maker
    code = disassemble()
    symbols = subprocess.run([tool('nm'), os.path.join(PROBE, 'build/stages_probe.elf')], capture_output=True, text=True, check=True).stdout
    entry = int(re.search(r'([0-9a-f]+) T tracedBlock', symbols)[1], 16)
    print('%% of a 64-sample block, the guitar at rest%s' % ('' if not board else ' (difference with the board)'))
    errors = []
    with tempfile.TemporaryDirectory() as folder, concurrent.futures.ProcessPoolExecutor(min(6, os.cpu_count() or 1)) as pool:
        for name, counted, predicted, lines in pool.map(measure, numbers, *([x] * len(numbers) for x in (code, entry, emulator, folder))):
            if options.effects and name not in options.effects: continue
            text = '%-16s emulator %5.1f  predicted %5.1f  new PSRAM lines %3d' % (name, counted, predicted, lines)
            if name in board:
                errors.append(predicted / board[name] - 1)
                text += '  board %5.1f (%+.0f%%, emulator %+.0f%%)' % (board[name], 100 * errors[-1], 100 * (counted / board[name] - 1))
            print(text, flush=True)
    if errors: print('error: %.1f%% rms, %.1f%% at worst' % (100 * (sum(e * e for e in errors) / len(errors)) ** 0.5, 100 * max(map(abs, errors))))


if __name__ == '__main__':
    main()
